// The UDP media core and the bitrate controller in one loop: the real Sender,
// Receiver and BitrateController, wired as UdpMediaPath and the capture loop
// wire them, over a simulated link with a rate, a queue that drops at its end
// and a round trip. The content and the encoder are models (sizes only).
// A simulation, not a network measurement.
//
// Field 2026-11-23, a game on a local PC at 144 fps (NVENC, round trip 8-10 ms,
// a path that carried 45-58 Mbps for 47 minutes right after): desktop content
// probed the target to 78.7 Mbps, a minute of idle kept it, the game started
// at it, and the target fell 78.7 -> 25 -> 8.3 Mbps (its floor) and stayed
// there for two minutes of freezes.
#include "arrival_frame_rate.hpp"
#include "bitrate_controller.hpp"
#include "tile_link_budget.hpp"
#include "reference_history.hpp"
#include "path_frame_rate.hpp"
#include "udp_path_pause.hpp"
#include "udp_return_late.hpp"
#include "../../../native/windows_video/udp_media.hpp"
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <optional>
#include <iostream>
#include <map>
#include <queue>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace multitap::udp;
using Bytes = std::vector<uint8_t>;
constexpr uint64_t ms = 1000, second = 1000000;
long long checks = 0; int failures = 0;
bool keepGoing = false;  // --keep-going: every failed check is printed and the rest still runs (to compare rules)
void require(bool value, const std::string& reason) { if (!value) { if (!keepGoing) throw std::runtime_error(reason); ++failures; std::printf("FAILED: %s\n", reason.c_str()); return; } ++checks; }

Bytes media(bool key, uint16_t epoch, uint64_t pts, size_t payload) {
  Bytes value(12 + payload, 0x5a); value[0] = 1; value[1] = key ? 1 : 0; value[2] = uint8_t(epoch); value[3] = uint8_t(epoch >> 8);
  for (unsigned n = 0; n < 8; ++n) value[4 + n] = uint8_t(pts >> (8 * n));
  return value;
}

enum class Content { idle, desktop, game, office };
struct Scenario {
  std::string name;
  int width = 1264, height = 760, fps = 144, start = 20000000, maximum = 100000000;
  uint64_t durationUs = 120 * second, rttUs = 8000, queueUs = 40000;
  std::function<double(uint64_t)> capacity = [](uint64_t) { return 60e6; };
  std::function<Content(uint64_t)> content = [](uint64_t) { return Content::game; };
  double lossPct = 0;          // random loss on the way to the client
  bool parity = true;          // false: a client that takes none
  // The way to the Host (the client's reports and its other small datagrams): random loss, and a delay of another flow's.
  double reportLossPct = 0; std::function<uint64_t(uint64_t)> reportDelay;
  // A wireless last hop that goes off the air (a scan): from each of these times, for pauseUs, nothing
  // passes either way. The access point holds up to holdBytes for the client and drops the rest; all
  // of it leaves when the pause ends. Field 2026-11-24 (a viewing PC on Wi-Fi): 0.3 s, one to five
  // minutes apart, the low-rate desktop late and whole, the 60 Mbps one short of about 120 datagrams.
  std::vector<uint64_t> pauses; uint64_t pauseUs = 300000; size_t holdBytes = 2000000;
  // Interference on that hop: this share (per cent) of what passes is lost, either way, by time.
  std::function<double(uint64_t)> lossAt;
  double gameDemand = 90e6;    // what the encoder emits for the game when the target allows it
  // The way to the Host alone is late (return-late-v1): what the client sends on UDP from `from` on arrives together
  // at from + udpUs, what it sends on the broker channel at from + wssUs. The way to the client is as ever.
  struct Late { uint64_t from, udpUs, wssUs; }; std::vector<Late> late; bool lateRule = true;
  // How the encoder answers a LOSS (reference_history.hpp): 0 an IDR; 1 a P-frame while the client's last good
  // frame is among its last 16 (reference invalidation: NVENC on a GPU with several reference frames before
  // Host 1.1.40); 2 a P-frame from a long-term reference the client holds, begun at the first LOSS's IDR.
  int recovery = 2;
  // The frame rate follows the target (path_frame_rate.hpp); false: the stream keeps its rate and that rate's floor (a Host before 1.1.41).
  bool frameRate = true;
  // What a frame of the game costs at the encoder's worst quality, in bits per pixel: it cannot make one smaller
  // (measured on a Tesla P40 at QP 50-51: 6.5 KB for 2084x1340, 0.0185).
  double encoderLeast = 0.0185;
  uint64_t restartAtUs = 0;    // a new stream (a resize): a new epoch and a key frame
  size_t idrBytes = 40000;     // the least an IDR takes, whatever the target
  int silentRetries = 0;       // UdpMediaPath: key frames tried again on UDP before the stream leaves it
  bool arrival = true;         // the controller is told what arrived (false: counts only, as a Host before 1.1.39)
  uint64_t audioUs = 0;        // a sound message this often (0: none)
  // The client's stream.feedback on the broker channel: every 100 ms while media arrives. After a pause it is
  // heard again this much later than the path is back (TCP's own retransmission).
  uint64_t wssLagUs = 0;
  // UdpMediaPath's rule on silence. true: udp_path_pause.hpp, as built. false: a Host before 1.1.63 (a verdict a
  // second after the last report that showed video; held only when both channels were unheard a full second then).
  bool pauseRule = true;
  // The client's ping on the broker channel (each second, the next after the answer; one written while its
  // network is away is heard when the channel is back) tells that rule its network works. false: Host 1.1.63,
  // which heard nothing of it.
  bool pingRule = true;
  // The desktop's own rate (arrival_frame_rate.hpp): how many changed pictures a second the game gives the loop
  // (unset: one every tick). The encoder budgets a frame as the target over the rate it is told. toldRule 0: the
  // pacing (a Host before 1.1.65); 1: the lowest rate that holds everything the stream ever showed (1.1.65 to
  // 1.1.67); 2: as built.
  std::function<double(uint64_t)> desktopRate; int toldRule = 2;
  // Another flow's delay on the way to the client, in microseconds at a time: on top of every datagram, whatever
  // our rate (a queue we do not fill).
  std::function<uint64_t(uint64_t)> foreign;
  // path-edge-v1 (bitrate_controller.hpp): a queue the rate's own raise is filling is stepped back from. false: a
  // Host before 1.1.69.
  bool edgeRule = true;
  // path-floor-v1 (bitrate_controller.hpp): a standing delay that is not our queue becomes the floor. false: a Host before 1.1.88.
  bool floorRule = true;
  // path-noise-v1 (bitrate_controller.hpp): a round trip that varies by itself. false: a Host before 1.1.88.
  bool noiseRule = true;
  // Match UdpMediaPath's switch from WSS to UDP on a fresh key frame.
  // Leave the older steady-state comparisons on their original sequence.
  bool keyOnProof = false;
  // Office work (Content::office): a new page every pageUs on average (between half and one and a half of it), a few
  // pictures of video and then its tiles (pageTiles bytes, between 0.4 and 1.6 of it) in packets as
  // lossless_tile_source.hpp makes them; typing between the pages.
  uint64_t pageUs = 4 * second; size_t pageTiles = 500000;
  uint64_t scrollUs = 0;  // every third page comes by scrolling there for this long: full frames all the while
  // A Host PC short of processor time: from, length. Nothing of the Host runs in these spans (capture, pump, reads);
  // the network and the client go on.
  std::vector<std::pair<uint64_t, uint64_t>> held;
  // office-rate-v1 (bitrate_controller.hpp, tile_link_budget.hpp). false: a Host before 1.1.82, whose tile packets
  // and bucket were 256 KB at any rate.
  bool officeRule = true;
  int pagePictures = 6;  // of full size, at the start of a page
  bool spareRule = true;  // repair-spare-v1 (udp_media.hpp). false: a Host before 1.1.95
};
struct Result {
  std::vector<double> targetMbps, sentMbps, arrivedMbps;  // per second
  std::vector<int> lostPerSecond, keysPerSecond, shownPerSecond;
  int generated = 0, delivered = 0, idrs = 0, recoveries = 0, backlogKeys = 0, clientKeys = 0, stalls = 0, fallbacks = 0;
  uint64_t stallUs = 0, longestStallUs = 0, wssUs = 0, gaps = 0;
  int returned = 0;  // and came back at once, the silence having been the reports' own
  int patientMs = 0;  // how long the stream stayed on UDP only by return-late-v1, in pumps of a millisecond
  int tries = 0, held = 0;  // UdpMediaPath: key frames asked again on silence (cause 3); pauses of the client's network held through
  std::vector<uint32_t> left;  // the cause of each departure for WebSocket
  std::vector<uint64_t> leftAtUs;  // and when
  // Picture gaps of 100 ms or more (a hitch the eye sees, short of a stall) and their total.
  int hitches = 0; uint64_t hitchUs = 0;
  uint64_t firstPictureUs = 0, longestEarlyGapUs = 0;
  int hitchesEarly = 0;
  // From 60 s on: how old a picture was when the client had it whole, in bins of 1 ms.
  std::vector<uint32_t> ages = std::vector<uint32_t>(2001, 0);
  int ageAt(double share) const { double n = 0, c = 0; for (const auto v : ages) n += v; for (size_t k = 0; k < ages.size(); ++k) { c += ages[k]; if (c >= share * n) return int(k); } return int(ages.size()) - 1; }
  // The told rate: how often it rose and fell, and the game's frames told under the pacing.
  int rises = 0, falls = 0, toldUnder = 0;
  // From 60 s on (a stream that has found its rate): picture gaps of 50 ms and of 100 ms or more, recovery frames,
  // and the link's queue each millisecond in bins of 1 ms. In the whole run: the controller's step-backs.
  int gaps50 = 0, hitchesLate = 0, recoveriesLate = 0; uint64_t edges = 0, floors = 0;
  // Office work: how long each page took from its change until the client had all its tiles, in ms, and when.
  std::vector<std::pair<uint64_t, double>> pages; int tilesRefused = 0;
  // The large pictures of office work: how many reached the client (they, or a newer one) 100 ms and 250 ms after they were made.
  int pictures = 0, late100 = 0, late250 = 0; double worstMs = 0; uint64_t refused = 0, repaired = 0;
  double pageMs(uint64_t from, uint64_t to, double share) const { std::vector<double> v; for (const auto& [at, took] : pages) if (at >= from && at < to) v.push_back(took); if (v.empty()) return 0; std::sort(v.begin(), v.end()); return v[std::min(v.size() - 1, size_t(share * double(v.size())))]; }
  std::vector<uint32_t> queueBins = std::vector<uint32_t>(6001, 0);
  std::vector<uint32_t> earlyBins = std::vector<uint32_t>(6001, 0);
  double queueMean() const { double s = 0, n = 0; for (size_t k = 0; k < queueBins.size(); ++k) { s += double(k) * queueBins[k]; n += queueBins[k]; } return n ? s / n : 0; }
  double queueAt(double share, bool early = false) const {
    const auto& bins = early ? earlyBins : queueBins;
    double n = 0, c = 0;
    for (const auto v : bins) n += v;
    for (size_t k = 0; k < bins.size(); ++k) { c += bins[k]; if (c >= share * n) return double(k); }
    return double(bins.size() - 1);
  }
  double target(uint64_t atUs) const { return targetMbps[std::min(targetMbps.size() - 1, size_t(atUs / second))]; }
  double lowest(uint64_t from, uint64_t to) const { double v = 1e9; for (size_t n = size_t(from / second); n < size_t(to / second) && n < targetMbps.size(); ++n) v = std::min(v, targetMbps[n]); return v; }
  double mean(const std::vector<double>& values, uint64_t from, uint64_t to) const { double s = 0; int count = 0; for (size_t n = size_t(from / second); n < size_t(to / second) && n < values.size(); ++n) { s += values[n]; ++count; } return count ? s / count : 0; }
  int lost(uint64_t from, uint64_t to) const { int s = 0; for (size_t n = size_t(from / second); n < size_t(to / second) && n < lostPerSecond.size(); ++n) s += lostPerSecond[n]; return s; }
  int framesBetween(uint64_t from, uint64_t to) const { int s = 0; for (size_t n = size_t(from / second); n < size_t(to / second) && n < shownPerSecond.size(); ++n) s += shownPerSecond[n]; return s; }
  int keys(uint64_t from, uint64_t to) const { int s = 0; for (size_t n = size_t(from / second); n < size_t(to / second) && n < keysPerSecond.size(); ++n) s += keysPerSecond[n]; return s; }
};

class Link {
 public:
  Link(uint64_t seed, std::function<double(uint64_t)> rate, uint64_t delayUs, uint64_t queueUs, double lossPct) : random_(seed), rate_(std::move(rate)), delayUs_(delayUs), queueUs_(queueUs), lossPct_(lossPct) {}
  void pauses(std::vector<uint64_t> from, uint64_t lengthUs, size_t holdBytes) { pauses_ = std::move(from); pauseUs_ = lengthUs; hold_ = holdBytes; }
  void lossAt(std::function<double(uint64_t)> pct) { lossAt_ = std::move(pct); }
  bool send(const uint8_t* data, size_t size, uint64_t now) {
    if (uniform() * 100 < lossPct_ + (lossAt_ ? lossAt_(now) : 0)) return false;
    for (const uint64_t from : pauses_) if (now >= from && now < from + pauseUs_) {
      // Off the air: held until the pause ends, in order, while the hold has room.
      if (heldFor_ != from) { heldFor_ = from; held_ = 0; }
      if (held_ + size > hold_) return false;
      held_ += size; free_ = std::max(free_, from + pauseUs_) + uint64_t(double(size + 28) * 8e6 / std::max(rate_(from + pauseUs_), 1.0));
      queue_.push({free_ + delayUs_, order_++, Bytes(data, data + size)});
      return true;
    }
    if (queueUs_ && free_ > now + queueUs_) return false;  // the queue is full: dropped at its end
    free_ = std::max(free_, now) + uint64_t(double(size + 28) * 8e6 / std::max(rate_(now), 1.0));
    // Another flow's delay comes on top; the datagrams stay in order.
    last_ = std::max(last_, free_ + delayUs_ + (foreign_ ? foreign_(now) : 0));
    queue_.push({last_, order_++, Bytes(data, data + size)});
    return true;
  }
  void foreign(std::function<uint64_t(uint64_t)> delay) { foreign_ = std::move(delay); }
  double queuedMs(uint64_t now) const { return free_ > now ? double(free_ - now) / 1000 : 0; }
  template <class F> void arrive(uint64_t now, F handle) { while (!queue_.empty() && queue_.top().at <= now) { handle(queue_.top().bytes); queue_.pop(); } }
 private:
  struct Packet { uint64_t at, order; Bytes bytes; bool operator>(const Packet& o) const { return at != o.at ? at > o.at : order > o.order; } };
  double uniform() { return double(random_() >> 11) / double(1ull << 53); }
  std::mt19937_64 random_; std::function<double(uint64_t)> rate_; uint64_t delayUs_, queueUs_; double lossPct_; uint64_t free_ = 0, order_ = 0;
  std::vector<uint64_t> pauses_; uint64_t pauseUs_ = 0, heldFor_ = 0; size_t hold_ = 0, held_ = 0; std::function<double(uint64_t)> lossAt_;
  std::function<uint64_t(uint64_t)> foreign_; uint64_t last_ = 0;
  std::priority_queue<Packet, std::vector<Packet>, std::greater<Packet>> queue_;
};

bool traceRequested = false;

Result simulate(const Scenario& s, uint64_t seed) {
  Result r; std::mt19937_64 random(seed);
  const auto uniform = [&] { return double(random() >> 11) / double(1ull << 53); };
  host::BitrateController controller(s.start, s.maximum, s.fps); controller.geometry(s.width, s.height, s.fps, s.frameRate ? host::pathFrameLowest(s.fps) : 0); controller.pathChanged(); controller.pathEdge(s.edgeRule); controller.officeRate(s.officeRule); controller.pathFloor(s.floorRule); controller.pathNoise(s.noiseRule);
  host::PathFrameRate ladder(s.fps); int paced = s.fps; const double least = s.encoderLeast * s.width * s.height / 8;
  Sender sender(controller.target(), 1000, [&] { return random() | 1; });
  std::map<uint64_t, uint64_t> made;  // game pictures on their way: when each was captured
  sender.spareRepairs(s.spareRule);
  Receiver receiver(1, 1000, s.parity); Receiver::Output out; Plain plain;
  Link forward(seed + 1, s.capacity, s.rttUs / 2, s.queueUs, s.lossPct), reverse(seed + 2, [](uint64_t) { return 1e9; }, s.rttUs / 2, 0, s.reportLossPct);
  if (!s.pauses.empty()) { forward.pauses(s.pauses, s.pauseUs, s.holdBytes); reverse.pauses(s.pauses, s.pauseUs, size_t(1) << 30); }
  if (s.lossAt) { forward.lossAt(s.lossAt); reverse.lossAt(s.lossAt); }
  if (s.foreign) forward.foreign(s.foreign);
  if (s.reportDelay) reverse.foreign(s.reportDelay);
  if (!s.late.empty()) reverse.foreign([&s](uint64_t t) { uint64_t wait = 0; for (const auto& l : s.late) if (t >= l.from && t < l.from + l.udpUs) wait = std::max(wait, l.from + l.udpUs - t); return wait; });
  const auto brokerLate = [&s](uint64_t t) { uint64_t at = t + s.rttUs / 2; for (const auto& l : s.late) if (t >= l.from && t < l.from + l.wssUs) at = std::max(at, l.from + l.wssUs + s.rttUs / 2); return at; };
  uint16_t epoch = 1; uint64_t pts = 0, nextFrame = 1000, nextPump = 1000, nextClient = 1000, nextTick = 1000;
  // UdpMediaPath's own state.
  uint64_t keyFrameAt = 0, lossAt = 0, switchedAt = 1000, wssUntil = 0; uint32_t received = 0, lost = 0;
  uint64_t wireAt = 0, datagramsAt = 0; double meanDatagram = 1200; int retries = 0;
  bool forceIdr = true, answerLoss = false; uint64_t answerLastGood = 0;
  std::vector<uint64_t> recentPts;  // the encoder's last references (16, reference_history.hpp)
  std::optional<host::LongTermReferences> longTerm;  // once a LOSS came
  // The client's picture.
  uint64_t lastShown = 0, restarted = false;
  // Per-second accounting.
  uint64_t sentBytes = 0, arrivedBytes = 0; int lostNow = 0, keysNow = 0, shownNow = 0; uint64_t secondAt = second;
  uint64_t burstUntil = 0, nextBurst = 2 * second, lastIdleFrame = 0, nextAudio = 1000;
  // The broker channel: the client's stream.feedback, and UdpMediaPath's pause of the client's network.
  uint64_t nextWss = 1000, wssHeard = 0; bool mediaArrived = false, holding = false; std::deque<uint64_t> wssFlying; host::UdpPathPause pause; host::UdpReturnLate back;
  uint64_t nextPing = 1000, pingHeard = 0; std::deque<uint64_t> pingFlying;
  host::ArrivalFrameRate arrival; double due = 0; uint32_t everMost = 0, everFastest = 0; int toldBefore = 0;

  // Office work: the page shown, its tiles still to send, and the tile packets on their way.
  uint64_t nextPage = second, pageAt = 0, pageSettles = 0, nextTyping = 0, lastTiles = 0, tokensAt = 1000; size_t pageLeft = 0; int pageFrames = 0, pageCount = 0; double tokens = 256 * 1024;
  std::deque<std::pair<uint64_t, size_t>> recentVideo; struct TilePacket { uint64_t pts, at; size_t bytes; }; std::vector<TilePacket> tilesOut;
  size_t heldAt = 0; uint64_t heldUntil = 0, ranAt = 1000, lateUs = 0;

  for (uint64_t now = 1000; now < s.durationUs; now += 250) {
    while (heldAt < s.held.size() && s.held[heldAt].first <= now) { heldUntil = std::max(heldUntil, s.held[heldAt].first + s.held[heldAt].second); ++heldAt; }
    const bool hostHeld = now < heldUntil;
    if (!hostHeld) { lateUs = now - ranAt; ranAt = now; }  // how long the Host did not look: what it reads now may have waited that long
    if (hostHeld) { nextFrame = std::max(nextFrame, heldUntil); nextPump = std::max(nextPump, heldUntil); nextTick = std::max(nextTick, heldUntil); }
    const Content content = s.content(now);
    const bool onUdp = !wssUntil && (!s.keyOnProof || sender.proven());
    if (s.restartAtUs && !restarted && now >= s.restartAtUs) {
      // A resize: a new stream of a new epoch. Its first key frame switches to UDP again.
      restarted = true; ++epoch; receiver.setEpoch(epoch); forceIdr = true; longTerm.reset(); switchedAt = now; controller.geometry(s.width, s.height, s.fps, s.frameRate ? host::pathFrameLowest(s.fps) : 0); ladder = host::PathFrameRate(s.fps);
    }
    if (now >= nextFrame) {
      // The capture loop: the paced rate follows the target, and the encoder budgets each frame at it.
      if (s.frameRate) { paced = ladder.decide(now, int(controller.target()), s.width, s.height); controller.paced(paced); }
      const uint64_t frameUs = second / uint64_t(paced);
      nextFrame += frameUs;
      // The desktop's own rate: a tick has a changed picture when the desktop made one since the tick before.
      bool picture = true;
      if (s.desktopRate) { due += s.desktopRate(now) * double(frameUs) / 1e6; picture = due >= 1; if (picture) due = std::min(due - 1, 1.0); }
      int told = paced;
      if (s.desktopRate && s.toldRule == 2) told = arrival.rate(paced);
      else if (s.desktopRate && s.toldRule == 1) { everMost = std::max(everMost, arrival.peak()); everFastest = std::max(everFastest, arrival.fastest()); if (arrival.shown()) told = std::min(paced, host::arrivalCeiling(everMost, everFastest)); }
      if (toldBefore && told > toldBefore) ++r.rises; else if (toldBefore && told < toldBefore && paced >= toldBefore) ++r.falls;
      toldBefore = told;
      const double target = controller.target(), budget = target / 8 / told;
      size_t size = 0; bool tile = false;
      if (content == Content::game) { if (picture) { size = size_t(std::max(least, std::min(budget, s.gameDemand / 8 / s.fps) * (0.7 + 0.6 * uniform()))); if (s.desktopRate) { arrival.changed(now, paced); if (told < paced) ++r.toldUnder; } } }
      else if (content == Content::desktop) {
        // A page change every two seconds: 0.7 s of full frames with as many bytes of tiles, then light updates.
        if (now >= nextBurst) { burstUntil = now + 700 * ms; nextBurst = now + 2 * second; }
        if (now < burstUntil) { size = size_t(budget * (0.8 + 0.4 * uniform())); tile = true; }
        else if (uniform() < 0.15) size = 3000;
      } else if (content == Content::office) {
        if (now >= nextPage) {
          if (!pageLeft && tilesOut.empty()) pageAt = now;  // a page turned before the last was whole counts from that one
          pageLeft = size_t(double(s.pageTiles) * (0.4 + 1.2 * uniform())); pageFrames = s.scrollUs && ++pageCount % 3 == 0 ? int(s.scrollUs / frameUs) : s.pagePictures; tilesOut.clear(); nextPage = now + uint64_t(double(s.pageUs) * (0.5 + uniform()));
        }
        // A picture of a new page fills the encoder's budget; then the screen rests and its tiles may go.
        if (pageFrames > 0) { --pageFrames; size = size_t(budget * (0.8 + 0.3 * uniform())); pageSettles = now + std::max<uint64_t>(30 * ms, 2 * frameUs); }
        else if (now >= nextTyping) { nextTyping = now + uint64_t(double(200 * ms) * (0.5 + uniform())); size = 3000; }
        while (!recentVideo.empty() && now - recentVideo.front().first > 500 * ms) recentVideo.pop_front();
        double used = 0; for (const auto& [at, bytes] : recentVideo) used += double(bytes) * 2;
        constexpr size_t tileMost = 262144; const size_t link = size_t(target / 8), packetMost = s.officeRule ? host::tilePacketLimit(link, tileMost) : tileMost, bucket = s.officeRule ? host::tileBucketLimit(link, tileMost) : tileMost;
        const double rate = std::max(62500.0, target / 8 - used); tokens = std::min(std::max(rate / 4, double(bucket)), tokens + rate * double(now - tokensAt) / 1e6); tokensAt = now;
        // A packet that was dropped here or given up is asked for again.
        for (size_t n = 0; n < tilesOut.size();) if (now - tilesOut[n].at > second) { pageLeft += tilesOut[n].bytes; tilesOut.erase(tilesOut.begin() + int64_t(n)); } else ++n;
        if (pageLeft && pageFrames == 0 && now >= pageSettles && tokens > 4096 && now - lastTiles >= 50 * ms) {
          const size_t bytes = std::min({pageLeft, size_t(tokens), packetMost}); tokens -= double(bytes); pageLeft -= bytes; lastTiles = now; pts += frameUs;
          controller.sent(now, true, epoch, pts - 1, bytes + 12, true);
          if (onUdp && sender.video(media(false, epoch, pts - 1, bytes), false, false).queued) tilesOut.push_back({pts - 1, now, bytes});
          else { ++r.tilesRefused; tilesOut.push_back({pts - 1, now, bytes}); }
        }
        if (size) recentVideo.push_back({now, size});
      } else if (now - lastIdleFrame >= second) { lastIdleFrame = now; size = 2000; }  // a still screen's refresh
      if (size || forceIdr) {
        pts += frameUs;
        const bool key = forceIdr;
        bool recovery = false;
        if (!key && answerLoss) {
          // The reference of the client's last good frame is still held, or a long-term one it has: a recovery frame; else an IDR.
          if (s.recovery == 1) recovery = std::find(recentPts.begin(), recentPts.end(), answerLastGood) != recentPts.end();
          else if (s.recovery == 2 && longTerm) recovery = longTerm->recover(answerLastGood).has_value();
          else if (s.recovery == 2) longTerm.emplace(4);
        }
        const bool idr = key || (answerLoss && !recovery);
        // A recovery frame: half as large again from the last good frame (a guess); from a long-term reference as large as the P-frames around it (measured on a Tesla P40, CBR with a one-frame VBV: 6.4-6.7 KB among 6.6 KB at 720p144, 15.7-16.6 among 16.3 at 1080p60, where an IDR took 1.3-2.3 times a P-frame). Twice a P-frame instead would cost more stalls than the IDRs it replaces.
        if (idr) size = std::max(size, s.idrBytes); else if (recovery) size = size_t(double(std::max<size_t>(size, 1200)) * (s.recovery == 2 ? 1.0 : 1.5));
        answerLoss = false; forceIdr = false;
        if (idr) { ++r.idrs; ++keysNow; recentPts.clear(); } else if (recovery) { ++r.recoveries; if (now >= 60 * second) ++r.recoveriesLate; }
        recentPts.push_back(pts); if (recentPts.size() > 16) recentPts.erase(recentPts.begin());
        if (longTerm) { const auto mark = longTerm->due(pts, idr); longTerm->encoded(pts, idr, mark); }
        if (content == Content::game) { ++r.generated; made[pts] = now; }
        if (content == Content::office && size > 20000) { ++r.pictures; made[pts] = now; }
        controller.sent(now, true, epoch, pts, size + 12, false);
        if (onUdp) {
          const auto admitted = sender.video(media(idr, epoch, pts, size), idr, recovery);
          if (admitted.requestKey && now - keyFrameAt >= keyframeIntervalUs / 2) { keyFrameAt = now; ++r.backlogKeys; forceIdr = true; if (const auto value = controller.udpBacklog(now)) sender.setTarget(*value, now); }
        }
        if (tile) {  // tiles ride beside the video, outside the encoder's budget
          const size_t tiles = size; controller.sent(now, true, epoch, pts, tiles + 12, true);
          if (onUdp) (void)sender.video(media(false, epoch, pts, tiles), false, false);
        }
      }
    }
    if (s.audioUs && now >= nextAudio) { nextAudio += s.audioUs; if (onUdp) { Bytes sound(12 + 160, 0x33); sound[0] = 2; (void)sender.audio(std::move(sound), true); } }
    while (!wssFlying.empty() && wssFlying.front() <= now) { wssHeard = now; wssFlying.pop_front(); }
    while (!pingFlying.empty() && pingFlying.front() <= now) { pingHeard = now; pingFlying.pop_front(); }
    if (now >= nextPump) {
      nextPump += 1000;
      while (sender.next(now, plain)) { sentBytes += plain.size + headerBytes + tagBytes; if (!forward.send(plain.bytes.data(), plain.size, now) && plain.bytes[0] == kindFragment) ++lostNow; }
      if (now >= 60 * second) ++r.queueBins[std::min<size_t>(6000, size_t(forward.queuedMs(now)))];
      if (now < 5 * second) ++r.earlyBins[std::min<size_t>(6000, size_t(forward.queuedMs(now)))];
      // UdpMediaPath: back on UDP at a key frame once the backoff allows a try; that is a switch, and
      // the key frame gets its second before silence counts again.
      if (wssUntil && now >= wssUntil) { wssUntil = 0; switchedAt = now; forceIdr = true; controller.pathChanged(); }
      // UdpMediaPath::decide: media made whole nowhere for a second sends the stream to WebSocket for a backoff.
      else if (onUdp) {
        const bool silent = sender.silent(now); const uint32_t cause = sender.silenceCause(now); bool hold = false;
        if (s.pauseRule) {
          // The client's network away (both channels unheard): no verdict; heard again, the video gets its second.
          const auto step = pause.step(now, sender.heardUs(), wssHeard, s.pingRule ? pingHeard : 0, silent, s.lateRule ? back.patience(now, host::UdpPathPause::aloneUs) : host::UdpPathPause::aloneUs);
          if (step.patient) ++r.patientMs;
          if (step.again) switchedAt = now;
          hold = step.hold;
          if (hold && !holding && silent && pause.lastingUs(now) >= feedbackSilenceUs) { holding = true; ++r.held; }
          if (!hold) holding = false;
        } else if (silent && now - switchedAt >= feedbackSilenceUs) {
          hold = cause == 1 && wssHeard && now > wssHeard && now - wssHeard >= feedbackSilenceUs;
          if (hold) { if (!holding) { holding = true; ++r.held; } }
          else if (holding) { holding = false; switchedAt = now; }
        } else holding = false;
        if (hold) {}
        else if (!silent || now - switchedAt < feedbackSilenceUs) { if (now - switchedAt >= feedbackSilenceUs) retries = 0; }
        else if (cause == 3 && retries < s.silentRetries) {
          // Datagrams arrive but no picture was made whole: once more from a key frame at the rate as it is now.
          ++retries; ++r.tries; switchedAt = now; sender.recovering(now); forceIdr = true;
          if (traceRequested) std::printf("    %.3f s: UDP silent (cause 3), key frame again (%d)\n", double(now) / 1e6, retries);
        } else {
          ++r.fallbacks; r.left.push_back(cause); r.leftAtUs.push_back(now); retries = 0; holding = false; pause.reset(); if (cause == 1) back.left(now);
          { uint64_t wait = probeBackoffFirstUs; for (int k = 1; k < r.fallbacks - r.returned; ++k) wait = std::min(wait * 2, probeBackoffMaximumUs); wssUntil = now + wait; }  // ProbeBackoff: 30 s, doubling to 5 minutes
          forceIdr = true; controller.pathChanged();
          if (traceRequested) std::printf("    %.3f s: UDP silent (cause %u), on WebSocket for %.0f s\n", double(now) / 1e6, cause, double(wssUntil - now) / 1e6);
        }
      }
      if (!onUdp) r.wssUs += 1000;
    }
    forward.arrive(now, [&](const Bytes& d) { arrivedBytes += d.size() + headerBytes + tagBytes; mediaArrived = mediaArrived || d[0] == kindFragment; receiver.datagram(d.data(), d.size(), now, out); });
    if (now >= nextWss) {
      nextWss += 100 * ms;
      if (mediaArrived) {
        uint64_t at = brokerLate(now);
        for (const uint64_t from : s.pauses) if (now >= from && now < from + s.pauseUs + s.wssLagUs) at = std::max(at, from + s.pauseUs + s.wssLagUs + s.rttUs / 2);
        wssFlying.push_back(at); mediaArrived = false;
      }
    }
    if (now >= nextPing) {
      nextPing += second;
      if (pingFlying.empty()) {
        uint64_t at = brokerLate(now);
        for (const uint64_t from : s.pauses) if (now >= from && now < from + s.pauseUs + s.wssLagUs) at = std::max(at, from + s.pauseUs + s.wssLagUs + s.rttUs / 2);
        pingFlying.push_back(at);
      }
    }
    if (now >= nextClient) {
      nextClient += 2000; receiver.tick(now, out);
      for (const auto& c : out.control) reverse.send(c.data(), c.size(), now);
      out.control.clear();
    }
    for (const auto& m : out.messages) {
      if (!m.video) continue;
      if (content == Content::office) {
        for (auto at = made.begin(); at != made.end() && at->first <= m.pts; at = made.erase(at)) { const double age = double(now - at->second) / 1000; r.late100 += age >= 100; r.late250 += age >= 250; r.worstMs = std::max(r.worstMs, age); }
        for (size_t n = 0; n < tilesOut.size(); ++n) if (tilesOut[n].pts == m.pts) { tilesOut.erase(tilesOut.begin() + int64_t(n)); if (!pageLeft && tilesOut.empty() && pageFrames == 0) r.pages.push_back({pageAt, double(now - pageAt) / 1000}); break; }
      }
      if (content == Content::game) {
        ++r.delivered; ++shownNow;
        if (const auto at = made.find(m.pts); at != made.end() && now >= 60 * second) ++r.ages[std::min<uint64_t>((now - at->second) / 1000, r.ages.size() - 1)];
        made.erase(made.begin(), made.upper_bound(m.pts));
        if (!r.firstPictureUs) {
          if (s.keyOnProof) require(m.key, "First UDP picture was not a key frame");
          r.firstPictureUs = now;
        }
        if (lastShown && now < 5 * second) {
          r.longestEarlyGapUs = std::max(r.longestEarlyGapUs, now - lastShown);
          if (now - lastShown >= 100 * ms) ++r.hitchesEarly;
        }
        if (lastShown && now - lastShown >= 250 * ms) { ++r.stalls; r.stallUs += now - lastShown; r.longestStallUs = std::max(r.longestStallUs, now - lastShown); }
        if (lastShown && now - lastShown >= 100 * ms) { ++r.hitches; r.hitchUs += now - lastShown; if (now >= 60 * second) ++r.hitchesLate; }
        if (lastShown && now - lastShown >= 50 * ms && now >= 60 * second) ++r.gaps50;
        lastShown = now;
      } else lastShown = 0;
    }
    out.messages.clear();
    if (!hostHeld) reverse.arrive(now, [&](const Bytes& d) {
      const bool proven = sender.proven();
      const auto c = sender.control(d.data(), d.size(), now);
      // UdpMediaPath: the silence it left for was the reports' own, so it comes back now.
      if (s.lateRule && d[0] == kindFeedback && back.report(now, sender.stats().datagrams, get32(d.data() + 6)) && wssUntil && back.mayReturn(now)) { wssUntil = now; ++r.returned; }
      if (s.keyOnProof && !proven && sender.proven()) {
        forceIdr = true; switchedAt = now; controller.pathChanged();
      }
      if (c.feedback) {
        const uint32_t arrived = c.received - received, given = c.lost - lost; received = c.received; lost = c.lost; r.gaps += given;
        // As UdpMediaPath: the wire bytes sent since the last report, and the same mean size for what arrived. Up to
        // udpReadLateUs + udpRestUs late is a resting thread's own pace (unreadUs); here every one of them rests.
        const uint64_t sentWire = sender.stats().wireBytes - wireAt, sentCount = sender.stats().datagrams - datagramsAt; wireAt = sender.stats().wireBytes; datagramsAt = sender.stats().datagrams;
        if (sentCount) meanDatagram = double(sentWire) / double(sentCount);
        if (onUdp) { (void)controller.udpFeedback(now, c.rttUs, arrived, given, s.arrival ? uint64_t(double(arrived) * meanDatagram) : 0, s.arrival ? sentWire : 0, s.officeRule && lateUs > 8000 ? lateUs : 0); sender.setTarget(controller.target(), now); if (s.officeRule) sender.setPace(controller.pace(now)); }
      }
      if (c.keyFrame && onUdp && c.epoch == epoch && now - keyFrameAt >= keyframeIntervalUs / 2) { keyFrameAt = now; ++r.clientKeys; forceIdr = true; }
      if (c.loss && c.lastGood && onUdp && c.epoch == epoch && now - lossAt >= 30000) { lossAt = now; sender.recovering(now); answerLoss = true; answerLastGood = c.lastGood; }
    });
    // On WebSocket the controller follows that path (not modelled): it is left as it was.
    if (now >= nextTick) { nextTick += 100 * ms; if (onUdp) if (const auto value = controller.tick(now)) sender.setTarget(*value, now); }
    // The loop stops before durationUs. Include the last second in the
    // per-second counters, including the last 120 s of the 180 s runs.
    if (now >= secondAt || (secondAt == s.durationUs && now + 250 == secondAt)) {
      r.targetMbps.push_back(controller.target() / 1e6); r.sentMbps.push_back(double(sentBytes) * 8 / 1e6); r.arrivedMbps.push_back(double(arrivedBytes) * 8 / 1e6);
      r.lostPerSecond.push_back(lostNow); r.keysPerSecond.push_back(keysNow); r.shownPerSecond.push_back(shownNow); shownNow = 0;
      if (traceRequested) std::printf("  %3llu s %s target %6.2f pace %5.1f sent %6.2f arrived %6.2f dropped %4d keys %2d %s\n", (unsigned long long)(secondAt / second), content == Content::game ? "game   " : content == Content::desktop ? "desktop" : content == Content::office ? "office " : "idle   ",
        controller.target() / 1e6, controller.pace(now) / 1e6, double(sentBytes) * 8 / 1e6, double(arrivedBytes) * 8 / 1e6, lostNow, keysNow, onUdp ? "" : "WSS");
      sentBytes = arrivedBytes = 0; lostNow = keysNow = 0; secondAt += second;
    }
  }
  r.edges = controller.edges(); r.floors = controller.floors(); r.refused = sender.stats().refused; r.repaired = sender.stats().repairs;
  return r;
}

void print(const Scenario& s, const Result& r, uint64_t from, uint64_t to) {
  std::printf("%-34s game %3llu-%3llu s: target mean %5.1f min %5.1f Mbps, arrived %5.1f Mbps, frames %d/%d, stalls %d (%.1f s, longest %.2f s), dropped %d, IDRs %d, recovery %d, backlog keys %d, client keys %d, WSS %.0f s\n",
    s.name.c_str(), (unsigned long long)(from / second), (unsigned long long)(to / second), r.mean(r.targetMbps, from, to), r.lowest(from, to), r.mean(r.arrivedMbps, from, to), r.delivered, r.generated,
    r.stalls, double(r.stallUs) / 1e6, double(r.longestStallUs) / 1e6, r.lost(from, to), r.keys(from, to), r.recoveries, r.backlogKeys, r.clientKeys, double(r.wssUs) / 1e6);
}

// docs/quality-checks.md P2. Keep individual runs so a bad seed cannot
// disappear into the mean. Only the simulator sees the link's actual queue.
void qualityRuns(bool startup = false) {
  struct Case { const char* name; int mbps, fps, rttMs; };
  const std::vector<Case> standard = {
    {"narrow", 12, 60, 8}, {"medium", 30, 60, 8}, {"wide", 100, 60, 8},
    {"fast", 30, 120, 8}, {"long-rtt", 30, 60, 80}, {"dip", 60, 60, 8}
  };
  const std::vector<Case> opening = {{"narrow", 12, 60, 8}, {"rise", 12, 60, 8}};
  const auto& cases = startup ? opening : standard;
  std::puts("link,seed,firstUs,earlyMaxGapUs,earlyHitches,earlyLost,earlyP95Ms,earlyMbps,lateHitches,lateLost,lateP95Ms,lateMbps,endMbps,allHitches,stalls,fallbacks");
  for (const auto& c : cases) for (int n = 0; n < (startup ? 60 : 10); ++n) {
    Scenario s; s.name = c.name; s.width = 1920; s.height = 1080; s.fps = c.fps;
    s.gameDemand = 400e6; s.durationUs = 180 * second; s.silentRetries = 2; s.rttUs = c.rttMs * ms; s.keyOnProof = true;
    s.capacity = [dip = s.name == "dip", rise = s.name == "rise", mbps = c.mbps](uint64_t at) {
      if (rise && at >= 15 * second) return 60e6;
      return dip && at >= 70 * second && at < 100 * second ? 12e6 : mbps * 1e6;
    };
    // Keep the original ten runs, then the two independent series used
    // to check recovery. The two links start with identical traffic.
    const int seed = n < 10 ? 0x5eed + n * 7919
      : n < 20 ? 0x39f7d + (n - 10) * 7919 : 0xfabcd + (n - 20) * 7907;
    const Result r = simulate(s, seed);
    require(r.firstPictureUs && r.arrivedMbps.size() == 180, s.name + ": missing picture or incomplete window");
    std::printf("%s,%d,%llu,%llu,%d,%d,%.0f,%.3f,%d,%d,%.0f,%.3f,%.3f,%d,%d,%d\n",
      c.name, seed, (unsigned long long)r.firstPictureUs, (unsigned long long)r.longestEarlyGapUs,
      r.hitchesEarly, r.lost(0, 5 * second), r.queueAt(0.95, true), r.mean(r.arrivedMbps, 0, 5 * second),
      r.hitchesLate, r.lost(60 * second, s.durationUs), r.queueAt(0.95), r.mean(r.arrivedMbps, 60 * second, s.durationUs),
      r.mean(r.arrivedMbps, 150 * second, s.durationUs), r.hitches, r.stalls, r.fallbacks);
    std::fflush(stdout);
  }
}

// A Host PC short of processor time: spans of `shortest` to `longest` in which nothing of it runs, `everyUs` apart on average.
std::vector<std::pair<uint64_t, uint64_t>> busyHost(uint64_t from, uint64_t to, uint64_t everyUs, uint64_t shortest, uint64_t longest, uint64_t seed) {
  std::mt19937_64 random(seed); const auto uniform = [&] { return double(random() >> 11) / double(1ull << 53); };
  std::vector<std::pair<uint64_t, uint64_t>> spans;
  for (uint64_t at = from; at < to; at += uint64_t(double(everyUs) * (0.2 + 1.6 * uniform()))) spans.push_back({at, shortest + uint64_t(double(longest - shortest) * uniform())});
  return spans;
}
// Its processors all taken for two to three seconds out of five: every wait of the Host ends this much late, again and again.
std::vector<std::pair<uint64_t, uint64_t>> starvedHost(uint64_t from, uint64_t to, uint64_t shortest, uint64_t longest, uint64_t seed) {
  std::mt19937_64 random(seed); const auto uniform = [&] { return double(random() >> 11) / double(1ull << 53); };
  std::vector<std::pair<uint64_t, uint64_t>> spans;
  for (uint64_t spell = from; spell < to; spell += 5 * second) {
    const uint64_t end = spell + uint64_t(double(second) * (2 + uniform()));
    for (uint64_t at = spell; at < end;) { const uint64_t held = shortest + uint64_t(double(longest - shortest) * uniform()); spans.push_back({at, held}); at += held + ms + uint64_t(double(4 * ms) * uniform()); }
  }
  return spans;
}
// Another flow's delay, new every 100 ms: up to `topUs`, mostly little of it (the square of a uniform number).
std::function<uint64_t(uint64_t)> jitter(uint64_t topUs, uint64_t seed) {
  return [topUs, seed](uint64_t at) {
    uint64_t x = (at / (100 * ms) + 1) * 0x9e3779b97f4a7c15ull + seed; x ^= x >> 31; x *= 0xbf58476d1ce4e5b9ull; x ^= x >> 29;
    const double u = double(x >> 11) / double(1ull << 53); return uint64_t(double(topUs) * u * u);
  };
}
// Office work (office-rate-v1): a 1712x1292 desktop, a page every four seconds and typing between, sound, a round trip
// of 25 ms; a Host before 1.1.82 against this one. `late`: what the Host's own threads are held from 20 to 60 s.
struct Office { const char* name; double mbps; int startMbps; uint64_t scrollUs = 0, jitterUs = 0; enum { prompt, busy, starved } late = prompt; uint64_t shortestUs = 0, longestUs = 0; };
struct OfficeSum { double early = 0, target = 0, lowest = 1e9, page = 0, page95 = 0; int dropped = 0, backlogKeys = 0, wss = 0; };
OfficeSum officeRun(const Office& c, bool rule) {
  OfficeSum sum;
  for (int seed = 0; seed < 5; ++seed) {
    Scenario s; s.name = c.name; s.width = 1712; s.height = 1292; s.fps = 60; s.start = c.startMbps * 1000000; s.durationUs = 120 * second; s.rttUs = (c.jitterUs ? 45 : 25) * ms; s.silentRetries = 2; s.keyOnProof = true; s.officeRule = s.floorRule = s.noiseRule = rule;
    s.capacity = [m = c.mbps](uint64_t) { return m * 1e6; }; s.content = [](uint64_t) { return Content::office; }; s.audioUs = 10 * ms; s.scrollUs = c.scrollUs;
    if (c.jitterUs) s.foreign = jitter(c.jitterUs, uint64_t(seed));
    if (c.late == Office::busy) s.held = busyHost(20 * second, 60 * second, 4 * c.longestUs, c.shortestUs, c.longestUs, 77 + uint64_t(seed));
    if (c.late == Office::starved) s.held = starvedHost(20 * second, 60 * second, c.shortestUs, c.longestUs, 77 + uint64_t(seed));
    const Result r = simulate(s, 0x5eed + uint64_t(seed) * 7919);
    sum.early += r.mean(r.targetMbps, 10 * second, 60 * second) / 5; sum.target += r.mean(r.targetMbps, 60 * second, 120 * second) / 5; sum.lowest = std::min(sum.lowest, r.lowest(5 * second, 120 * second));
    sum.page += r.pageMs(5 * second, 120 * second, 0.5) / 5; sum.page95 += r.pageMs(5 * second, 120 * second, 0.95) / 5;
    sum.dropped += r.lost(0, 120 * second); sum.backlogKeys += r.backlogKeys; sum.wss += r.wssUs > second;
  }
  std::printf("%-34s %-12s %8.1f %8.1f %7.1f %8.0f %8.0f %8d %6d\n", c.name, rule ? "as built" : "Host 1.1.81", sum.early, sum.target, sum.lowest, sum.page, sum.page95, sum.dropped, sum.backlogKeys);
  return sum;
}
void officeHeader() { std::printf("%-34s %-12s %8s %8s %7s %8s %8s %8s %6s\n", "office work, 120 s x5", "", "10-60 s", "60-120 s", "lowest", "page ms", "95 %", "dropped", "full"); }
// --office: more of them, to look at; nothing is required.
void officeRuns() {
  const std::vector<Office> cases{
    {"100 Mbps", 100, 20}, {"100 Mbps, from 8", 100, 8}, {"100 Mbps, from the floor", 100, 2}, {"100 Mbps, scrolls", 100, 20, 1500 * ms}, {"100 Mbps, scrolls, from 5", 100, 5, 1500 * ms},
    {"30 Mbps", 30, 20}, {"30 Mbps, from the floor", 30, 2}, {"12 Mbps", 12, 20}, {"12 Mbps, scrolls", 12, 20, 1500 * ms}, {"5 Mbps", 5, 20},
    {"jitter 80 ms", 100, 20, 0, 80 * ms}, {"jitter 40 ms, scrolls", 100, 20, 1500 * ms, 40 * ms}, {"jitter 80 ms, scrolls", 100, 20, 1500 * ms, 80 * ms},
    {"Host late 5-40 ms, scrolls", 100, 20, 1500 * ms, 0, Office::busy, 5 * ms, 40 * ms}, {"Host late 20-100 ms, scrolls", 100, 20, 1500 * ms, 0, Office::busy, 20 * ms, 100 * ms}, {"Host late 50-300 ms, scrolls", 100, 20, 1500 * ms, 0, Office::busy, 50 * ms, 300 * ms},
    {"Host starved 20-80 ms", 100, 20, 0, 0, Office::starved, 20 * ms, 80 * ms}, {"Host starved 50-150 ms, scrolls", 100, 20, 1500 * ms, 0, Office::starved, 50 * ms, 150 * ms},
    {"starved 20-80, jitter 40, scrolls", 100, 20, 1500 * ms, 40 * ms, Office::starved, 20 * ms, 80 * ms}, {"starved 20-80, jitter 80, scrolls", 100, 20, 1500 * ms, 80 * ms, Office::starved, 20 * ms, 80 * ms}};
  officeHeader();
  for (const auto& c : cases) { officeRun(c, false); officeRun(c, true); }
}

// repair-spare-v1 (udp_media.hpp): a page of a large desktop is a few pictures of a quarter megabyte, and a run of their
// datagrams does not arrive.
struct Flip { const char* name; double mbps; uint64_t queueUs; int fps, pictures, startMbps, rttMs; uint64_t goneUs = 0; bool game = false; uint64_t scrollUs = 0; };
void flipHeader() { std::printf("%-36s %-12s %7s %8s %8s %7s %8s %8s %8s %7s %6s %6s %7s\n", "pages of a large desktop, 120 s x5", "", "target", "pictures", "over 100", "250 ms", "worst ms", "refused", "repairs", "dropped", "IDRs", "P ans.", "page 95"); }
struct FlipSum { int pictures = 0, late100 = 0, late250 = 0, dropped = 0, idrs = 0, recoveries = 0, wss = 0; double worst = 0, target = 0, page = 0; uint64_t refused = 0, repaired = 0; };
FlipSum flipRun(const Flip& c, bool rule) {
  FlipSum sum; auto& [pictures, late100, late250, dropped, idrs, recoveries, wss, worst, target, page, refused, repaired] = sum;
  for (int seed = 0; seed < 5; ++seed) {
    Scenario s; s.name = c.name; s.width = 2100; s.height = 1286; s.fps = c.fps; s.start = c.startMbps * 1000000; s.durationUs = 120 * second; s.rttUs = uint64_t(c.rttMs) * ms; s.queueUs = c.queueUs; s.silentRetries = 2; s.keyOnProof = true; s.spareRule = rule;
    s.capacity = [m = c.mbps](uint64_t) { return m * 1e6; }; s.audioUs = 10 * ms; s.pagePictures = c.pictures; s.scrollUs = c.scrollUs; if (!c.game) s.content = [](uint64_t) { return Content::office; };
    if (c.goneUs) s.lossAt = [gone = c.goneUs, seed](uint64_t at) { const uint64_t spell = at / (500 * ms); uint64_t x = (spell + 1) * 0x9e3779b97f4a7c15ull + uint64_t(seed); x ^= x >> 31; x *= 0xbf58476d1ce4e5b9ull; x ^= x >> 29; const uint64_t from = spell * 500 * ms + x % (400 * ms); return at >= from && at < from + gone ? 100.0 : 0.0; };
    const Result r = simulate(s, 0x5eed + uint64_t(seed) * 7919);
    if (c.game) { pictures += r.generated; late100 += r.hitches; late250 += r.stalls; worst = std::max(worst, double(r.longestStallUs) / 1000); } else { pictures += r.pictures; late100 += r.late100; late250 += r.late250; worst = std::max(worst, r.worstMs); page += r.pageMs(5 * second, 120 * second, 0.95) / 5; }
    target += r.mean(r.targetMbps, 10 * second, 120 * second) / 5; dropped += r.lost(0, 120 * second); idrs += r.idrs; recoveries += r.recoveries; refused += r.refused; repaired += r.repaired; wss += r.wssUs > second;
  }
  std::printf("%-36s %-12s %7.1f %8d %8d %7d %8.0f %8llu %8llu %7d %6d %6d %7.0f\n", c.name, rule ? "as built" : "Host 1.1.94", target, pictures, late100, late250, worst, (unsigned long long)refused, (unsigned long long)repaired, dropped, idrs, recoveries, page);
  return sum;
}
std::vector<Flip> flipCases() {
  return {
      Flip{"62 Mbps, 20 ms queue, 25 fps x3", 62, 20 * ms, 25, 3, 55, 9}, Flip{"62 Mbps, 20 ms queue, 60 fps x6", 62, 20 * ms, 60, 6, 55, 9}, Flip{"62 Mbps, 10 ms queue, 25 fps x3", 62, 10 * ms, 25, 3, 55, 9}, Flip{"62 Mbps, 40 ms queue, 25 fps x3", 62, 40 * ms, 25, 3, 55, 9},
      Flip{"200 Mbps, gone 10 ms, 25 fps x3", 200, 20 * ms, 25, 3, 55, 9, 10 * ms}, Flip{"200 Mbps, gone 25 ms, 25 fps x3", 200, 20 * ms, 25, 3, 55, 9, 25 * ms}, Flip{"62 Mbps, gone 25 ms, 25 fps x3", 62, 20 * ms, 25, 3, 55, 9, 25 * ms}, Flip{"62 Mbps, gone 25 ms, 60 fps x6", 62, 20 * ms, 60, 6, 55, 9, 25 * ms},
      Flip{"30 Mbps, gone 25 ms, 60 fps x6", 30, 20 * ms, 60, 6, 25, 25, 25 * ms}, Flip{"12 Mbps, 20 ms queue, 60 fps x6", 12, 20 * ms, 60, 6, 20, 25}, Flip{"62 Mbps, scrolls", 62, 20 * ms, 60, 6, 55, 9, 0, false, 1500 * ms},
      Flip{"game at 144, 60 Mbps", 60, 20 * ms, 144, 6, 55, 9, 0, true}, Flip{"game at 144, 60 Mbps, gone 25 ms", 60, 20 * ms, 144, 6, 55, 9, 25 * ms, true}, Flip{"game at 60, 20 Mbps, gone 25 ms", 20, 20 * ms, 60, 6, 20, 9, 25 * ms, true}};
}
// --flips: the table alone; nothing is required.
void flipRuns() { flipHeader(); for (const auto& c : flipCases()) for (const bool rule : {false, true}) flipRun(c, rule); }

// path-floor-v1: the way becomes longer at 60 s, or a queue of ours stands; a Host before 1.1.88 against this one.
struct Longer { const char* name; bool office; int fps; double demandMbps; std::function<double(uint64_t)> mbps; std::function<uint64_t(uint64_t)> delay; uint64_t queueUs = 40000; uint64_t scrollUs = 0; double reportLossPct = 0; };
struct LongerSum { double before = 0, soon = 0, later = 0, lowest = 1e9, arrived = 0, page = 0, queue95 = 0; int hitches = 0, dropped = 0, stalls = 0, wss = 0; uint64_t floors = 0; };
LongerSum longerRun(const Longer& c, bool rule) {
  constexpr int seeds = 4; LongerSum sum;
  for (int seed = 0; seed < seeds; ++seed) {
    Scenario s; s.name = c.name; s.fps = c.fps; s.width = c.office ? 1712 : 1920; s.height = c.office ? 1292 : 1080; s.gameDemand = c.demandMbps * 1e6; s.durationUs = 130 * second; s.rttUs = 10 * ms; s.queueUs = c.queueUs;
    s.silentRetries = 2; s.keyOnProof = true; s.audioUs = 10 * ms; s.floorRule = s.noiseRule = rule; s.scrollUs = c.scrollUs; s.reportLossPct = c.reportLossPct; if (c.reportLossPct > 0) s.reportDelay = jitter(30 * ms, 11 + uint64_t(seed));
    s.capacity = [m = c.mbps](uint64_t at) { return m(at) * 1e6; }; if (c.delay) s.foreign = c.delay; if (c.office) s.content = [](uint64_t) { return Content::office; };
    const Result r = simulate(s, 0x5eed + uint64_t(seed) * 7919);
    sum.before += r.mean(r.targetMbps, 45 * second, 60 * second) / seeds; sum.soon += r.mean(r.targetMbps, 62 * second, 75 * second) / seeds; sum.later += r.mean(r.targetMbps, 75 * second, 130 * second) / seeds; sum.lowest = std::min(sum.lowest, r.lowest(61 * second, 130 * second));
    sum.arrived += r.mean(r.arrivedMbps, 62 * second, 130 * second) / seeds; if (c.office) sum.page += r.pageMs(62 * second, 130 * second, 0.5) / seeds; sum.queue95 += r.queueAt(0.95) / seeds;
    sum.hitches += r.hitchesLate; sum.dropped += r.lost(60 * second, 130 * second); sum.stalls += r.stalls; sum.wss += r.wssUs > second; sum.floors += r.floors;
  }
  std::printf("%-38s %-12s %7.1f %7.1f %7.1f %7.1f %8.1f %7.0f %7.0f %8d %8d %6d %4d %6llu\n", c.name, rule ? "as built" : "Host 1.1.87", sum.before, sum.soon, sum.later, sum.lowest, sum.arrived, sum.page, sum.queue95, sum.hitches, sum.dropped, sum.stalls, sum.wss, (unsigned long long)sum.floors);
  return sum;
}
void longerHeader() { std::printf("%-38s %-12s %7s %7s %7s %7s %8s %7s %7s %8s %8s %6s %4s %6s\n", "a longer way from 60 s on, 130 s x4", "", "before", "62-75", "75-130", "lowest", "arrived", "page ms", "queue95", "hitches", "dropped", "stalls", "wss", "floors"); }
std::function<double(uint64_t)> wide(double mbps) { return [mbps](uint64_t) { return mbps; }; }
std::function<uint64_t(uint64_t)> after(uint64_t addUs, uint64_t untilUs = UINT64_MAX) { return [addUs, untilUs](uint64_t at) { return at >= 60 * second && at < untilUs ? addUs : uint64_t(0); }; }
std::function<uint64_t(uint64_t)> both(std::function<uint64_t(uint64_t)> a, std::function<uint64_t(uint64_t)> b) { return [a, b](uint64_t at) { return a(at) + b(at); }; }
std::vector<Longer> longerCases() {
  const auto narrower = [](double from, double to) { return [from, to](uint64_t at) { return at < 60 * second ? from : to; }; };
  return {
    {"game, 60 Mbps, 80 ms from the start", false, 60, 90, wide(60), [](uint64_t) { return uint64_t(80 * ms); }}, {"game, 60 Mbps, +80 ms", false, 60, 90, wide(60), after(80 * ms)}, {"game, 60 Mbps, +40 ms", false, 60, 90, wide(60), after(40 * ms)}, {"game at 120, 300 Mbps, +80 ms", false, 120, 400, wide(300), after(80 * ms)},
    {"game, 60 Mbps, +80 ms for 20 s", false, 60, 90, wide(60), after(80 * ms, 80 * second)}, {"game, 60 Mbps, +60 ms, jitter 40", false, 60, 90, wide(60), both(after(60 * ms), jitter(40 * ms, 5))},
    {"office, 100 Mbps, +40 ms", true, 60, 0, wide(100), after(40 * ms)}, {"office, 100 Mbps, +80 ms", true, 60, 0, wide(100), after(80 * ms)}, {"office, 100 Mbps, +200 ms", true, 60, 0, wide(100), after(200 * ms)},
    {"office, 100 Mbps, +80, scrolls", true, 60, 0, wide(100), after(80 * ms), 40000, 1500 * ms}, {"office, 100 Mbps, +60, jitter 40", true, 60, 0, wide(100), both(after(60 * ms), jitter(40 * ms, 9))}, {"office, 12 Mbps, +80 ms", true, 60, 0, wide(12), after(80 * ms)},
    // Another flow takes half of the link and keeps its queue full.
    {"game, 60 to 30 Mbps, +60 ms", false, 60, 90, narrower(60, 30), after(60 * ms)},
    // Our own queue, deep (a second): it must not be taken for the path's.
    {"own: game, 60 to 25, queue 1 s", false, 60, 90, narrower(60, 25), nullptr, 1000 * ms}, {"own: game, 60 to 8, queue 1 s", false, 60, 90, narrower(60, 8), nullptr, 1000 * ms}, {"own: game, 20 Mbps, queue 1 s", false, 60, 90, wide(20), nullptr, 1000 * ms},
    {"own: game, 10-40 Mbps, queue 0.5 s", false, 60, 90, [](uint64_t at) { return 25 + 15 * std::sin(double(at) / 1e6 * 0.8); }, jitter(30 * ms, 3), 500 * ms}, {"own: office, 5 Mbps, queue 1 s", true, 60, 0, wide(5), nullptr, 1000 * ms}, {"own: office, 3 Mbps, scrolls, queue 1 s", true, 60, 0, wide(3), nullptr, 1000 * ms, 1500 * ms},
    // A link hardly wider than the rate's floor: no cut drains the queue, and reports that come early, late or not at all
    // make one half second look like more than another.
    {"own: game, 30 to 2.75, queue 2 s, jitter", false, 60, 90, narrower(30, 2.75), jitter(30 * ms, 7), 2000 * ms, 0, 5}, {"own: game, 30 to 2.75, queue 4 s, jitter", false, 60, 90, narrower(30, 2.75), jitter(30 * ms, 7), 4000 * ms, 0, 5}, {"own: game, 30 to 3.5, queue 3 s", false, 60, 90, narrower(30, 3.5), nullptr, 3000 * ms, 0, 5},
  };
}
// --jitter: another flow's delay, new every 100 ms or every 20 ms; nothing is required.
std::function<uint64_t(uint64_t)> quick(uint64_t topUs, uint64_t seed) { const auto slow = jitter(topUs, seed); return [slow](uint64_t at) { return slow(at * 5); }; }
struct Varied { const char* name; int fps; double mbps, demand; std::function<uint64_t(uint64_t)> delay; uint64_t queueUs = 40000; };
struct VariedSum { double target = 0, arrived = 0, lowest = 1e9, queue95 = 0; int hitches = 0, dropped = 0, stalls = 0; uint64_t edges = 0; };
enum class Rules { noEdge, before, built };  // a Host before 1.1.69, one before 1.1.88, this one
void variedHeader() { std::printf("%-38s %-12s %8s %8s %7s %7s %8s %8s %7s %6s\n", "a delay that varies, 60-130 s x4", "", "target", "arrived", "lowest", "queue95", "hitches", "dropped", "stalls", "backs"); }
VariedSum variedRun(const Varied& c, Rules rules) {
  VariedSum sum;
  for (int seed = 0; seed < 4; ++seed) {
    Scenario s; s.name = c.name; s.fps = c.fps; s.width = 1920; s.height = 1080; s.gameDemand = c.demand * 1e6; s.durationUs = 130 * second; s.rttUs = 10 * ms; s.queueUs = c.queueUs; s.silentRetries = 2; s.keyOnProof = true; s.audioUs = 10 * ms;
    s.edgeRule = rules != Rules::noEdge; s.floorRule = s.noiseRule = rules == Rules::built; s.capacity = [m = c.mbps](uint64_t) { return m * 1e6; }; if (c.delay) s.foreign = c.delay;
    const Result r = simulate(s, 0x5eed + uint64_t(seed) * 7919);
    sum.target += r.mean(r.targetMbps, 60 * second, 130 * second) / 4; sum.arrived += r.mean(r.arrivedMbps, 60 * second, 130 * second) / 4; sum.lowest = std::min(sum.lowest, r.lowest(60 * second, 130 * second)); sum.queue95 += r.queueAt(0.95) / 4;
    sum.hitches += r.hitchesLate; sum.dropped += r.lost(60 * second, 130 * second); sum.stalls += r.stalls; sum.edges += r.edges;
  }
  std::printf("%-38s %-12s %8.1f %8.1f %7.1f %7.0f %8d %8d %7d %6llu\n", c.name, rules == Rules::built ? "as built" : rules == Rules::before ? "Host 1.1.87" : "Host 1.1.68", sum.target, sum.arrived, sum.lowest, sum.queue95, sum.hitches, sum.dropped, sum.stalls, (unsigned long long)sum.edges);
  return sum;
}
void variedRuns() {
  variedHeader();
  for (const Varied& c : {Varied{"60 Mbps, none", 60, 60, 90, nullptr}, Varied{"60 Mbps, 10 ms", 60, 60, 90, jitter(10 * ms, 3)}, Varied{"60 Mbps, 20 ms", 60, 60, 90, jitter(20 * ms, 3)}, Varied{"60 Mbps, 40 ms", 60, 60, 90, jitter(40 * ms, 3)}, Varied{"60 Mbps, 80 ms", 60, 60, 90, jitter(80 * ms, 3)},
       Varied{"60 Mbps, 20 ms, quick", 60, 60, 90, quick(20 * ms, 3)}, Varied{"60 Mbps, 40 ms, quick", 60, 60, 90, quick(40 * ms, 3)}, Varied{"300 Mbps at 120, 20 ms", 120, 300, 400, jitter(20 * ms, 3)}, Varied{"300 Mbps at 120, 40 ms", 120, 300, 400, jitter(40 * ms, 3)},
       Varied{"20 Mbps, 20 ms", 60, 20, 90, jitter(20 * ms, 3)}, Varied{"20 Mbps, 40 ms, queue 200 ms", 60, 20, 90, jitter(40 * ms, 3), 200 * ms}, Varied{"20 Mbps, none, queue 200 ms", 60, 20, 90, nullptr, 200 * ms}})
    for (const Rules rules : {Rules::noEdge, Rules::before, Rules::built}) variedRun(c, rules);
}
// steady-loss-v1 (udp_media.hpp): a line the stream fills that also loses datagrams by itself, as a phone's or a hotel's
// does. The client that takes no parity waits a round trip for each loss.
struct Lossy { const char* name; double mbps; int rttMs; double lossPct; int fps; };
struct LossySum { double arrived = 0; int hitches = 0, gaps50 = 0, stalls = 0, median = 0, p95 = 0; uint64_t wssUs = 0; };
LossySum lossyRun(const Lossy& c, bool parity) {
  Result all; LossySum sum;
  for (int seed = 0; seed < 4; ++seed) {
    Scenario s; s.name = c.name; s.fps = c.fps; s.maximum = 60000000; s.durationUs = 130 * second; s.rttUs = uint64_t(c.rttMs) * ms; s.queueUs = 100 * ms; s.lossPct = s.reportLossPct = c.lossPct; s.silentRetries = 2; s.keyOnProof = true; s.frameRate = true; s.parity = parity;
    s.capacity = [m = c.mbps](uint64_t) { return m * 1e6; };
    const Result r = simulate(s, 0x5eed + uint64_t(seed) * 7919);
    sum.arrived += r.mean(r.arrivedMbps, 60 * second, 130 * second) / 4; sum.hitches += r.hitchesLate; sum.gaps50 += r.gaps50; sum.stalls += r.stalls; sum.wssUs += r.wssUs; for (size_t k = 0; k < all.ages.size(); ++k) all.ages[k] += r.ages[k];
  }
  sum.median = all.ageAt(0.5); sum.p95 = all.ageAt(0.95);
  std::printf("%-38s %-12s %8.1f %8d %8d %7d %9d %7d\n", c.name, parity ? "as built" : "no parity", sum.arrived, sum.hitches, sum.gaps50, sum.stalls, sum.median, sum.p95);
  return sum;
}
std::vector<Lossy> lossyCases() { return {{"12 Mbps, 70 ms away, 1 % lost", 12, 70, 1, 60}, {"30 Mbps, 40 ms away, 0.5 % lost", 30, 40, 0.5, 60}, {"60 Mbps at 144, 8 ms away, 0.5 % lost", 60, 8, 0.5, 144}}; }
void lossyHeader() { std::printf("%-38s %-12s %8s %8s %8s %7s %9s %7s\n", "a full line that loses, 60-130 s x4", "", "arrived", "hitches", "gaps 50", "stalls", "median ms", "95 %"); }
// --lossy, --floor: the table alone; nothing is required.
void lossyRuns() { lossyHeader(); for (const auto& c : lossyCases()) for (const bool parity : {false, true}) lossyRun(c, parity); }
void longerRuns() { longerHeader(); for (const auto& c : longerCases()) { longerRun(c, false); longerRun(c, true); } }

// Desktop work, a minute of nothing, then a game: the field day's order.
Scenario fieldDay(bool recovers, uint64_t restartAtUs = 0) {
  Scenario s; s.name = std::string("desktop-idle-game") + (recovers ? "" : ", IDR per loss") + (restartAtUs ? ", resize" : "");
  s.durationUs = 150 * second; s.recovery = recovers ? 2 : 0; s.restartAtUs = restartAtUs;
  s.content = [](uint64_t at) { return at < 25 * second ? Content::desktop : at < 85 * second ? Content::idle : Content::game; };
  return s;
}

// return-late-v1 (udp_return_late.hpp): only the way to the Host is late. Ten minutes; from 60 s on, for eight
// of them, what the client sends is held up for 0.7 to 2.2 s, 2 to 12 s apart, the broker channel between a
// third and one and a half times as long (field 2026-12-19, one desktop's 271 rows). Nothing is lost and the
// way out is as ever. "Host 1.1.82" took it for a dead path and spent minutes on WebSocket, whose own stalls in
// that stretch are not modelled. Then UDP gone for good in the middle of it, with the memory at its freshest.
Scenario lateScenario(int seed, bool still, bool rule) {
  Scenario s; s.name = "late"; s.width = 1920; s.height = 1080; s.fps = 60; s.maximum = 20000000; s.gameDemand = 20e6; s.durationUs = 600 * second; s.silentRetries = 2; s.lateRule = rule;
  s.capacity = [](uint64_t) { return 300e6; }; s.audioUs = 10 * ms;
  if (still) s.content = [](uint64_t) { return Content::idle; };
  std::mt19937_64 random(0x1a7e + uint64_t(seed)); const auto between = [&](double a, double b) { return a + (b - a) * double(random() >> 11) / double(1ull << 53); };
  for (uint64_t t = 60 * second; t < 540 * second;) { const uint64_t length = uint64_t(between(0.7, 2.2) * 1e6); s.late.push_back({t, length, uint64_t(double(length) * between(0.33, 1.5))}); t += length + uint64_t(between(2, 12) * 1e6); }
  return s;
}
void lateRuns() {
  std::printf("%-32s %-12s %5s %6s %6s %7s %7s %7s %8s %5s %7s\n", "the way to the Host late, x5", "", "left", "back", "held", "WSS s", "patient", "stalls", "longest", "IDRs", "target");
  for (const bool still : {true, false}) for (int k = 0; k < 2; ++k) {
    int left = 0, returned = 0, held = 0, stalls = 0, idrs = 0; double wss = 0, longest = 0, patient = 0, target = 0;
    for (int seed = 0; seed < 5; ++seed) {
      const Result r = simulate(lateScenario(seed, still, k == 1), 0x1a7e + uint64_t(seed) * 7919);
      { double sum = 0; for (size_t n = 60; n < 540 && n < r.targetMbps.size(); ++n) sum += r.targetMbps[n]; target += sum / 480 / 5; }
      left += r.fallbacks; returned += r.returned; held += r.held; stalls += r.stalls; idrs += r.idrs; wss += double(r.wssUs) / 1e6; patient += r.patientMs / 1000.0; longest = std::max(longest, double(r.longestStallUs) / 1e6);
    }
    std::printf("%-32s %-12s %5d %6d %6d %7.1f %7.1f %7d %8.2f %5d %7.1f\n", still ? "still+sound" : "60 fps", k ? "as built" : "Host 1.1.82", left, returned, held, wss, patient, stalls, longest, idrs, target);
    const std::string name = std::string("late ") + (still ? "still" : "60 fps");
    if (!k) { require(wss >= 600, name + ": the model no longer shows a Host 1.1.82 leaving a path that works"); continue; }
    // The first silence of a session is judged as before, nothing being known yet, and is taken back.
    require(left <= 5 && returned == left && wss <= 15, name + ": a path whose reports alone are late was left");
  }
  for (const bool still : {true, false}) {
    double soonest = 1e9, latest = 0; int returned = 0;
    for (int seed = 0; seed < 5; ++seed) {
      Scenario s = lateScenario(seed, still, true); const uint64_t from = 200 * second + uint64_t(seed) * 1370 * ms; s.durationUs = 300 * second;
      s.lossAt = [from](uint64_t t) { return t >= from ? 100.0 : 0.0; };
      const Result r = simulate(s, 0x1a7e + uint64_t(seed) * 7919); double after = 1e9;
      for (const uint64_t at : r.leftAtUs) if (at > from) { after = double(at - from) / 1e6; break; }
      returned += r.returned; soonest = std::min(soonest, after); latest = std::max(latest, after);
    }
    std::printf("%-32s %-12s left %.2f to %.2f s after\n", still ? "still+sound, then UDP dead" : "60 fps, then UDP dead", "as built", soonest, latest);
    require(latest <= 7.5, "late, then dead: a dead UDP path was held longer than its patience");
  }
}
}

// The client's saver choice: 30 fps and an automatic rate that starts at its ceiling of 8 Mbps. It must never pass that ceiling,
// follow a line that carries less without leaving UDP, and be back at 8 once the line carries it again.
void saverRuns() {
  struct Case { const char* name; int width, height; std::function<double(uint64_t)> capacity; };
  const auto steady = [](double mbps) { return [mbps](uint64_t) { return mbps * 1e6; }; };
  const std::vector<Case> cases{
    {"saver, 100 Mbps", 1920, 1080, steady(100)},
    {"saver, 100 Mbps, 4K", 3840, 2160, steady(100)},
    {"saver, 5 Mbps", 1920, 1080, steady(5)},
    {"saver, 60-4-60 Mbps", 1920, 1080, [](uint64_t at) { return at >= 40 * second && at < 80 * second ? 4e6 : 60e6; }},
  };
  for (size_t n = 0; n < cases.size(); ++n) for (int seed = 0; seed < 5; ++seed) {
    const auto& c = cases[n];
    Scenario s; s.name = c.name; s.width = c.width; s.height = c.height; s.fps = 30; s.start = s.maximum = 8000000; s.durationUs = 120 * second; s.rttUs = 40 * ms; s.queueUs = 100 * ms;
    s.silentRetries = 2; s.keyOnProof = true; s.audioUs = 10 * ms; s.capacity = c.capacity;
    const Result r = simulate(s, 0x5eed + uint64_t(seed) * 7919); print(s, r, 30 * second, 120 * second);
    require(*std::max_element(r.targetMbps.begin(), r.targetMbps.end()) <= 8, s.name + ": the rate went over its ceiling");
    require(r.fallbacks == 0, s.name + ": the stream left UDP");
    require(r.delivered >= 0.95 * r.generated && double(r.longestStallUs) / 1e6 <= 2, s.name + ": the picture did not keep up");
    if (n <= 1) require(r.lowest(0, 120 * second) >= 7.9 && r.stalls == 0, s.name + ": a wide line did not simply carry the ceiling");
    if (n == 2) require(r.mean(r.targetMbps, 30 * second, 120 * second) >= 3.5 && r.mean(r.targetMbps, 30 * second, 120 * second) <= 5, s.name + ": 5 Mbps were not used, or not followed");
    if (n == 3) require(r.mean(r.targetMbps, 50 * second, 80 * second) <= 4 && r.lowest(100 * second, 120 * second) >= 7.9, s.name + ": a line that narrowed was not followed, or its rate not taken again within 20 s");
  }
}

int main(int argc, char** argv) {
  try {
    if (argc == 2 && std::string(argv[1]) == "--saver") { saverRuns(); return 0; }
    if (argc == 2 && std::string(argv[1]) == "--quality") { qualityRuns(); return 0; }
    if (argc == 2 && std::string(argv[1]) == "--quality-startup") { qualityRuns(true); return 0; }
    if (argc == 2 && std::string(argv[1]) == "--office") { officeRuns(); return 0; }
    if (argc == 2 && std::string(argv[1]) == "--flips") { flipRuns(); return 0; }
    if (argc == 2 && std::string(argv[1]) == "--late") { lateRuns(); return 0; }
    if (argc == 2 && std::string(argv[1]) == "--floor") { longerRuns(); return 0; }
    if (argc == 2 && std::string(argv[1]) == "--lossy") { lossyRuns(); return 0; }
    if (argc == 2 && std::string(argv[1]) == "--jitter") { variedRuns(); return 0; }
    traceRequested = argc == 2 && std::string(argv[1]) == "--trace"; keepGoing = argc == 2 && std::string(argv[1]) == "--keep-going";
    std::printf("SIMULATION: the real Sender, Receiver and BitrateController over a modelled link (60 Mbps, a 40 ms queue, an 8 ms round trip unless named), a 144 fps game. Not a network measurement.\n");
    {  // The field day's order: desktop work, a minute of nothing, then the game.
      const Scenario s = fieldDay(false); const Result r = simulate(s, 0x5eed); print(s, r, 85 * second, 150 * second);
      require(r.stalls == 0 && r.wssUs == 0 && r.lowest(87 * second, 150 * second) >= 25, "desktop, idle, game: the game did not simply run on a path that carries it");
    }
    {  // The target already at 78.7 Mbps when the game starts (what the field had): one episode, then the path's rate.
      Scenario s; s.name = "stale 78.7 Mbps target, then the game"; s.start = 78700000; s.durationUs = 130 * second; s.recovery = 0;
      s.content = [](uint64_t at) { return at < 10 * second ? Content::idle : Content::game; };
      const Result r = simulate(s, 0x5eed); print(s, r, 10 * second, 130 * second);
      require(r.stalls <= 1 && r.wssUs == 0 && r.lowest(12 * second, 130 * second) >= 30 && r.mean(r.arrivedMbps, 12 * second, 130 * second) >= 50, "a stale target was not brought to the path's rate in one episode");
    }
    // A running game through what a path does, five seeds summed. "Host 1.1.39": a LOSS is answered without an
    // IDR only while the last good frame is among the encoder's last 16 (at 144 fps it rarely is). "Host 1.1.40":
    // the answer comes from a long-term reference. "as built": the frame rate follows the target as well. Before
    // those, a Host that was not told what arrived and left UDP at the first silent second: the released 1.2.1,
    // measured with this file against its headers (2026-11-23): link 60-25-60 73307/86405 frames, 35.6 s
    // stalled, 78 s on WebSocket; link 60-8-60 42088 frames, 159 s stalled, 293 s on WebSocket; outage
    // 63016 frames, 155 s stalled, 150 s on WebSocket; dips 11.2 Mbps arrived (the rate stayed at its floor).
    struct Case { const char* name; std::function<double(uint64_t)> capacity; double lossPct; uint64_t queueMs; };
    const auto between = [](uint64_t at, uint64_t from, uint64_t to) { return at >= from * second && at < to * second; };
    const std::vector<Case> cases{
      {"link 60-25-60", [=](uint64_t at) { return between(at, 40, 80) ? 25e6 : 60e6; }, 0, 40},
      {"link 60-8-60", [=](uint64_t at) { return between(at, 40, 80) ? 8e6 : 60e6; }, 0, 40},
      {"link 60-25-60, 8 ms queue", [=](uint64_t at) { return between(at, 40, 80) ? 25e6 : 60e6; }, 0, 8},
      {"outage 1.5 s", [](uint64_t at) { return at >= 60 * second && at < 61500 * ms ? 1e5 : 60e6; }, 0, 40},
      {"dips to 5 Mbps, 0.3 s every 6 s", [](uint64_t at) { return at % (6 * second) < 300 * ms && at > 10 * second ? 5e6 : 60e6; }, 0, 40},
      {"2 % random loss", [](uint64_t) { return 60e6; }, 2, 40},
      {"steady 60", [](uint64_t) { return 60e6; }, 0, 40},
    };
    std::printf("%-34s %-15s %13s %6s %8s %8s %7s %6s %6s %6s\n", "running game, 120 s x 5 seeds", "", "frames", "stalls", "stall s", "longest", "WSS s", "IDRs", "P ans.", "Mbps");
    for (size_t n = 0; n < cases.size(); ++n) {
      const auto& c = cases[n]; Result sum[3]; double mbps[3] = {};
      for (int k = 0; k < 3; ++k) for (int seed = 0; seed < 5; ++seed) {
        Scenario s; s.name = c.name; s.durationUs = 120 * second; s.capacity = c.capacity; s.lossPct = c.lossPct; s.queueUs = c.queueMs * ms; s.silentRetries = 2; s.recovery = k ? 2 : 1; s.frameRate = k == 2;
        const Result r = simulate(s, 0x5eed + uint64_t(seed) * 7919);
        sum[k].delivered += r.delivered; sum[k].generated += r.generated; sum[k].stalls += r.stalls; sum[k].stallUs += r.stallUs; sum[k].longestStallUs = std::max(sum[k].longestStallUs, r.longestStallUs);
        sum[k].wssUs += r.wssUs; sum[k].idrs += r.idrs; sum[k].recoveries += r.recoveries; mbps[k] += r.mean(r.arrivedMbps, 0, 120 * second) / 5;
      }
      for (int k = 0; k < 3; ++k) {
        char frames[32]; std::snprintf(frames, sizeof(frames), "%d/%d", sum[k].delivered, sum[k].generated);
        std::printf("%-34s %-15s %13s %6d %8.1f %8.2f %7.0f %6d %6d %6.1f\n", c.name, k == 2 ? "as built" : k ? "Host 1.1.40" : "Host 1.1.39", frames, sum[k].stalls, double(sum[k].stallUs) / 1e6, double(sum[k].longestStallUs) / 1e6, double(sum[k].wssUs) / 1e6, sum[k].idrs, sum[k].recoveries, mbps[k]);
      }
      const Result& r = sum[2]; mbps[1] = mbps[2];
      // A LOSS within reach is answered from a long-term reference: far fewer IDRs than a 16-frame window gives at 144 fps.
      if (sum[0].idrs >= 40) require(sum[1].idrs * 2 <= sum[0].idrs + 20 && sum[1].recoveries > sum[0].recoveries, std::string(c.name) + ": long-term references did not replace the IDRs"); const double share = double(r.delivered) / double(std::max(r.generated, 1)), stalled = double(r.stallUs) / 1e6, longest = double(r.longestStallUs) / 1e6;
      const std::string name = c.name;
      // No path here ends the binding, so nothing may send the stream to WebSocket.
      require(r.wssUs == 0, name + ": the stream left UDP");
      if (n == 0) require(share >= 0.96 && stalled <= 5 && longest <= 1, name + ": a link that halved was not followed");
      if (n == 1) require(share >= 0.93 && longest <= 2.5, name + ": a link at an eighth was not followed");
      if (n == 2) require(share >= 0.96 && r.idrs <= 60, name + ": a shallow queue was probed into again and again");
      if (n == 3) require(share >= 0.95 && longest <= 2.5, name + ": an outage cost more than itself");
      if (n == 4) require(mbps[1] >= 30 && longest <= 1, name + ": the rate did not come back between dips");
      if (n == 5) require(share >= 0.96 && mbps[1] >= 50, name + ": loss no rate changes lowered the rate");
      if (n == 6) require(r.stalls == 0 && mbps[1] >= 52 && r.idrs <= 80, name + ": a steady path was not simply used");
    }
    // The same game at a field picture's size, 2084x1340 at 144 fps: the old floor of the rate is 16 Mbps there,
    // so a path under 16 Mbps was sent more than it carries for as long as it stayed narrow.
    std::printf("%-34s %-15s %13s %6s %8s %8s %7s %6s %6s %6s\n", "2084x1340, 120 s x 5 seeds", "", "frames", "stalls", "stall s", "longest", "WSS s", "IDRs", "fps", "Mbps");
    const std::vector<Case> narrow{
      {"link 60-12-60", [=](uint64_t at) { return between(at, 40, 80) ? 12e6 : 60e6; }, 0, 40},
      {"link 60-8-60", [=](uint64_t at) { return between(at, 40, 80) ? 8e6 : 60e6; }, 0, 40},
      {"link 60-4-60", [=](uint64_t at) { return between(at, 40, 80) ? 4e6 : 60e6; }, 0, 40},
      {"steady 60", [](uint64_t) { return 60e6; }, 0, 40},
    };
    for (size_t n = 0; n < narrow.size(); ++n) {
      const auto& c = narrow[n]; Result sum[2]; double mbps[2] = {}, narrowMbps[2] = {}, narrowFps[2] = {};
      for (int k = 0; k < 2; ++k) for (int seed = 0; seed < 5; ++seed) {
        Scenario s; s.name = c.name; s.width = 2084; s.height = 1340; s.durationUs = 120 * second; s.capacity = c.capacity; s.queueUs = c.queueMs * ms; s.silentRetries = 2; s.frameRate = k == 1;
        const Result r = simulate(s, 0x5eed + uint64_t(seed) * 7919);
        sum[k].delivered += r.delivered; sum[k].generated += r.generated; sum[k].stalls += r.stalls; sum[k].stallUs += r.stallUs; sum[k].longestStallUs = std::max(sum[k].longestStallUs, r.longestStallUs);
        sum[k].wssUs += r.wssUs; sum[k].idrs += r.idrs; mbps[k] += r.mean(r.arrivedMbps, 0, 120 * second) / 5; narrowMbps[k] += r.mean(r.arrivedMbps, 45 * second, 80 * second) / 5; narrowFps[k] += double(r.framesBetween(45 * second, 80 * second)) / 35 / 5;
      }
      for (int k = 0; k < 2; ++k) {
        char frames[32]; std::snprintf(frames, sizeof(frames), "%d/%d", sum[k].delivered, sum[k].generated);
        std::printf("%-34s %-15s %13s %6d %8.1f %8.2f %7.0f %6d %6.0f %6.1f\n", c.name, k ? "as built" : "Host 1.1.40", frames, sum[k].stalls, double(sum[k].stallUs) / 1e6, double(sum[k].longestStallUs) / 1e6, double(sum[k].wssUs) / 1e6, sum[k].idrs, narrowFps[k], narrowMbps[k]);
      }
      const Result& r = sum[1]; const std::string name = std::string("2084x1340 ") + c.name; const double stalled = double(r.stallUs) / 1e6, longest = double(r.longestStallUs) / 1e6;
      if (n != 2) require(r.wssUs == 0, name + ": the stream left UDP");
      // While the link is narrow the stream uses it: most of what it carries arrives, at a lower frame rate, without long stalls.
      if (n == 0) require(narrowMbps[1] >= 9 && stalled <= 6 && longest <= 1.5 && narrowFps[1] >= 60, name + ": 12 Mbps were not used");
      if (n == 1) require(narrowMbps[1] >= 6 && stalled <= 8 && longest <= 2 && narrowFps[1] >= 40, name + ": 8 Mbps were not used");
      // n == 2, 4 Mbps: under what 30 frames of this picture need (3.4 Mbps at 0.04 bit per pixel, with nothing to spare
      // for a key frame or the way back). Shown, not required: this rule ends at its lowest rate.
      if (n == 3) require(r.stalls == 0 && narrowFps[1] >= 140 && mbps[1] >= 52, name + ": a wide path lost frames to the frame rate rule");
    }
    // A wireless pause or a burst of interference: the target is back within seconds (as built: 1 to 8 s after
    // pauses, 2 to 21 s after two seconds of loss). The field once took two minutes (2026-11-24, 100 to 30 Mbps
    // after two stalls two seconds apart): pauses of 0.3 s do not show it, the scan rows below do.
    {
      struct Wireless { const char* name; std::vector<uint64_t> at; size_t hold; double lossPct = 0; uint64_t lossUs = 0; };
      const std::vector<Wireless> wireless{
        {"20 % lost for 2 s at 60 s", {}, 0, 20, 2 * second},
        {"40 % lost for 2 s at 60 s", {}, 0, 40, 2 * second},
        {"70 % lost for 1 s at 60 s", {}, 0, 70, second},
        {"pause, then 30 % for 2 s", {60 * second}, 2000000, 30, 2 * second},
        {"one pause at 60 s, holds 2 MB", {60 * second}, 2000000},
        {"one pause at 60 s, holds 1 MB", {60 * second}, 1000000},
        {"two pauses, 60 s and 62 s", {60 * second, 62 * second}, 2000000},
        {"three pauses, 60, 62, 64 s", {60 * second, 62 * second, 64 * second}, 2000000},
      };
      std::printf("%-32s %5s %7s %6s %6s %6s %6s %6s %6s %8s %6s %7s %5s\n", "wireless pause 0.3 s, 2084x1340", "seed", "before", "+2 s", "+5 s", "+10 s", "+20 s", "+40 s", "+80 s", "back in", "stalls", "stall s", "IDRs");
      for (const auto& c : wireless) for (int seed = 0; seed < 3; ++seed) {
        Scenario s; s.name = c.name; s.width = 2084; s.height = 1340; s.fps = 120; s.durationUs = 180 * second; s.capacity = [](uint64_t) { return 300e6; }; s.silentRetries = 2;
        s.pauses = c.at; s.holdBytes = c.hold;
        if (c.lossUs) s.lossAt = [pct = c.lossPct, length = c.lossUs](uint64_t t) { return t >= 60 * second && t < 60 * second + length ? pct : 0.0; };
        const Result r = simulate(s, 0x5eed + uint64_t(seed) * 7919);
        const uint64_t at = c.at.empty() ? 60 * second : c.at.back(); const double before = r.mean(r.targetMbps, 50 * second, 59 * second);
        int back = -1; for (uint64_t t = at + second; t < s.durationUs; t += second) if (r.target(t) >= before * 0.9) { back = int((t - at) / second); break; }
        char took[16]; if (back < 0) std::snprintf(took, sizeof(took), "never"); else std::snprintf(took, sizeof(took), "%d s", back);
        require(back >= 0 && back <= (c.lossUs ? 30 : 15), std::string(c.name) + ": the target stayed low after a wireless pause or burst");
        std::printf("%-32s %5d %7.1f %6.1f %6.1f %6.1f %6.1f %6.1f %6.1f %8s %6d %7.2f %5d\n", c.name, seed, before, r.target(at + 2 * second), r.target(at + 5 * second), r.target(at + 10 * second), r.target(at + 20 * second), r.target(at + 40 * second), r.target(at + 80 * second), took, r.stalls, double(r.stallUs) / 1e6, r.idrs);
      }
    }
    // A wireless adapter that scans (field 2026-12-07: a viewing PC, every 35 minutes, its own scan counter in the
    // same 30 s each time): two pauses of half a second three seconds apart. A 1920x1080 stream at 60 fps that uses
    // its target, ten phases of the pause against the client's reports and the frames. Before path-pause-v2
    // (bitrate_controller.hpp) the first report after a pause, late by the pause, cut such a stream to what a paused
    // path had delivered, and what the pause dropped became the remembered limit. Measured with this file against
    // that controller: in every row the target fell to 4 % of what it was (60 to 2.7 Mbps), stood at 7 to 16 % ten
    // seconds after the second pause, and was not back at nine tenths when the run ended 37 s after it. As built:
    // 100 % throughout on the 300 Mbps link; on the 80 Mbps one a cut to 44-48 % for the queue the pause left,
    // undone within 1 to 5 s.
    {
      struct Scan { const char* name; double linkMbps; size_t hold; double least; };
      const std::vector<Scan> scans{{"300 Mbps link, holds 1 MB", 300, 1000000, 0.9}, {"300 Mbps link, holds 256 KB", 300, 262144, 0.9}, {"80 Mbps link, holds 1 MB", 80, 1000000, 0.3}, {"80 Mbps link, holds 256 KB", 80, 262144, 0.3}};
      std::printf("%-32s %6s %7s %8s %8s %8s %6s %7s %8s %5s %6s %6s\n", "scan: 0.5 s x2, 3 s apart, x10", "", "before", "lowest", "at +10 s", "back in", "stalls", "stall s", "longest", "IDRs", "recov", "WSS s");
      for (const auto& c : scans) {
        double before = 1e9, lowest = 1e9, later = 1e9, stalled = 0, longest = 0, wss = 0; int back = 0, stalls = 0, idrs = 0, recoveries = 0;
        for (int phase = 0; phase < 10; ++phase) {
          Scenario s; s.name = c.name; s.width = 1920; s.height = 1080; s.fps = 60; s.maximum = 60000000; s.gameDemand = 60e6; s.durationUs = 100 * second; s.silentRetries = 2;
          s.capacity = [rate = c.linkMbps * 1e6](uint64_t) { return rate; };
          const uint64_t at = 60 * second + uint64_t(phase) * 53 * ms; s.pauses = {at, at + 3 * second}; s.pauseUs = 500 * ms; s.holdBytes = c.hold;
          const Result r = simulate(s, 0x5eed + uint64_t(phase) * 7919);
          const double was = r.mean(r.targetMbps, 50 * second, 59 * second); int took = 99;
          for (uint64_t t = 64 * second; t < s.durationUs; t += second) if (r.target(t) >= was * 0.9) { took = int((t - 63 * second) / second); break; }
          before = std::min(before, was); lowest = std::min(lowest, r.lowest(60 * second, 100 * second) / was); later = std::min(later, r.target(73 * second) / was); back = std::max(back, took);
          stalls += r.stalls; stalled += double(r.stallUs) / 1e6; longest = std::max(longest, double(r.longestStallUs) / 1e6); idrs += r.idrs; recoveries += r.recoveries; wss += double(r.wssUs) / 1e6;
        }
        std::printf("%-32s %6s %7.1f %7.0f%% %7.0f%% %6d s %6d %7.2f %8.2f %5d %6d %6.0f\n", c.name, "", before, lowest * 100, later * 100, back, stalls, stalled, longest, idrs, recoveries, wss);
        // The rate stays: never under `least` of what it was (a link with little to spare drains what the pause left
        // behind it), at nine tenths of it within eight seconds of the second pause and from ten on, still on UDP.
        require(lowest >= c.least && back <= 8 && later >= 0.9 && wss == 0, std::string("scan, ") + c.name + ": two pauses of a scanning adapter lowered the rate");
        // The picture is away for the pause and what its loss costs, not more.
        require(longest <= 1.0, std::string("scan, ") + c.name + ": a pause of half a second cost more than a second of picture");
      }
    }
    // The same adapter away for longer: 0.9 to 1.7 s, twice, three seconds apart. The path's rule on silence
    // (udp_media_path.hpp) is a second without newer video made whole. "Host 1.1.62": the verdict came at fixed
    // times after the pause began, so a key frame was asked for into a network that was away (cause 3), and the
    // reports the client wrote while away, arriving first when it was back, sent the stream to WebSocket for 30 s
    // and more (cause 2). "as built" (udp_path_pause.hpp): both channels unheard is the client's network, no verdict
    // while that lasts, and the video gets its second from the first report after it. Two streams: one that uses
    // its target, and a still screen with sound (the client reports on the broker channel only while media
    // arrives). Two access points: one that keeps 1 MB for the client, and one that keeps 64 KB while the client's
    // stream.feedback is heard 0.3 s after the path. Ten phases each. The old rule fails where the pause ends just as
    // its second runs out (0.9 s: three of ten phases left UDP, a still screen was asked for eleven key frames);
    // from 1.2 s on both channels had been unheard for the full second it needed, and it held.
    {
      struct Away { const char* name; uint64_t pauseUs; bool still; size_t hold; uint64_t lagUs; };
      std::vector<Away> rows;
      for (const uint64_t length : {900 * ms, 1200 * ms, 1700 * ms}) for (const bool still : {false, true}) for (const bool shallow : {false, true}) {
        static char names[12][48]; char* name = names[rows.size()];
        std::snprintf(name, 48, "%.1f s, %s, %s", double(length) / 1e6, still ? "still+sound" : "60 fps", shallow ? "64 KB, lag" : "1 MB");
        rows.push_back({name, length, still, shallow ? size_t(65536) : size_t(1000000), shallow ? 300 * ms : 0});
      }
      std::printf("%-32s %-12s %5s %6s %6s %6s %6s %8s %5s %s\n", "scan: away x2, 3 s apart, x10", "", "left", "tries", "held", "WSS s", "stalls", "longest", "IDRs", "causes of leaving");
      for (const auto& c : rows) for (int k = 0; k < 2; ++k) {
        int left = 0, tries = 0, held = 0, stalls = 0, idrs = 0, causes[4] = {}; double wss = 0, longest = 0;
        for (int phase = 0; phase < 10; ++phase) {
          Scenario s; s.name = c.name; s.width = 1920; s.height = 1080; s.fps = 60; s.maximum = 60000000; s.gameDemand = 60e6; s.durationUs = 75 * second; s.silentRetries = 2;
          s.capacity = [](uint64_t) { return 300e6; }; s.audioUs = 10 * ms; s.wssLagUs = c.lagUs; s.pauseRule = k == 1;
          if (c.still) s.content = [](uint64_t) { return Content::idle; };
          const uint64_t at = 60 * second + uint64_t(phase) * 53 * ms; s.pauses = {at, at + 3 * second}; s.pauseUs = c.pauseUs; s.holdBytes = c.hold;
          const Result r = simulate(s, 0x5eed + uint64_t(phase) * 7919);
          left += r.fallbacks ? 1 : 0; tries += r.tries; held += r.held; stalls += r.stalls; idrs += r.idrs; wss += double(r.wssUs) / 1e6; longest = std::max(longest, double(r.longestStallUs) / 1e6);
          for (const uint32_t cause : r.left) if (cause < 4) ++causes[cause];
        }
        std::printf("%-32s %-12s %5d %6d %6d %6.0f %6d %8.2f %5d c1 %d c2 %d c3 %d\n", c.name, k ? "as built" : "Host 1.1.62", left, tries, held, wss, stalls, longest, idrs, causes[1], causes[2], causes[3]);
        if (!k) continue;
        // The stream stays on UDP, no key frame is asked for into the pause, and the picture is away for the pause
        // and what its loss costs.
        require(left == 0 && wss == 0, std::string("away ") + c.name + ": a pause of the client's network sent the stream to WebSocket");
        require(tries == 0, std::string("away ") + c.name + ": a key frame was asked for into a paused network");
        require(longest <= double(c.pauseUs) / 1e6 + 1.0, std::string("away ") + c.name + ": the picture stayed away a second longer than the network");
      }
    }
    // UDP carries nothing either way for a while, and the client's network works (its broker channel does).
    // Nothing arrives, so the client reports on neither channel, which is all "Host 1.1.63" heard: a pause, held
    // for as long as it lasted (the client's watchdog ends the session after 15 s without a picture). "as built":
    // the client's ping, each second whatever arrives, says its network is there; the first one a second after
    // its last UDP report gives UDP half a second more, then the stream goes to WebSocket. An outage of 1.2 s is
    // within what a pause gets and stays on UDP. Ten phases of the client's second each.
    {
      struct Dead { const char* name; uint64_t deadUs; };
      const Dead rows[] = {{"1.2 s", 1200 * ms}, {"3 s", 3 * second}, {"20 s", 20 * second}};
      std::printf("%-32s %-12s %5s %6s %10s %10s\n", "UDP dead, broker channel alive, x10", "", "left", "held", "soonest s", "latest s");
      for (const auto& c : rows) for (int k = 0; k < 2; ++k) {
        int left = 0, held = 0; double soonest = 1e9, latest = 0;
        for (int phase = 0; phase < 10; ++phase) {
          Scenario s; s.name = c.name; s.width = 1920; s.height = 1080; s.fps = 60; s.maximum = 60000000; s.gameDemand = 60e6; s.durationUs = 85 * second; s.silentRetries = 2;
          s.capacity = [](uint64_t) { return 300e6; }; s.audioUs = 10 * ms; s.pingRule = k == 1;
          const uint64_t at = 60 * second + uint64_t(phase) * 97 * ms, until = at + c.deadUs;
          s.lossAt = [at, until](uint64_t t) { return t >= at && t < until ? 100.0 : 0.0; };
          const Result r = simulate(s, 0xdead + uint64_t(phase) * 7919);
          held += r.held;
          if (r.fallbacks) { ++left; const double after = double(r.leftAtUs.front() - at) / 1e6; soonest = std::min(soonest, after); latest = std::max(latest, after); }
        }
        if (left) std::printf("%-32s %-12s %5d %6d %10.2f %10.2f\n", c.name, k ? "as built" : "Host 1.1.63", left, held, soonest, latest);
        else std::printf("%-32s %-12s %5d %6d %10s %10s\n", c.name, k ? "as built" : "Host 1.1.63", left, held, "-", "-");
        const std::string name = std::string("dead ") + c.name;
        // The scenario shows the hole: without the ping the stream stays on a path that carries nothing.
        if (!k) { require(left == 0, name + ": the model no longer shows a Host 1.1.63 holding a dead path"); continue; }
        if (c.deadUs < 1500 * ms) require(left == 0, name + ": a UDP outage shorter than a ping and half a second left UDP");
        else require(left == 10 && soonest >= 1.4 && latest <= 2.7, name + ": a dead UDP path was not left between a second and a half and two and a half");
      }
    }
    lateRuns();
    saverRuns();
    // A path that stalls 80 ms every 2.111 s for a minute (field 2026-11-26/27: flows through one Proxmox host's
    // physical card, in episodes of minutes; the card holds what it cannot send, up to its ring).
    {
      struct Periodic { const char* name; uint64_t pauseUs; size_t hold; };
      const std::vector<Periodic> periodic{{"80 ms / 2.111 s, holds 1 MB", 80 * ms, 1000000}, {"80 ms / 2.111 s, holds 256 KB", 80 * ms, 262144}, {"80 ms / 2.111 s, holds 64 KB", 80 * ms, 65536}};
      std::printf("%-32s %5s %7s %8s %8s %8s %8s %6s %7s %5s %6s %8s %7s\n", "periodic stall 60-120 s, 2084x1340", "seed", "before", "during", "+10 s", "+30 s", "back in", "stalls", "stall s", "IDRs", "recov", "hitches", "mean ms");
      for (const auto& c : periodic) for (int seed = 0; seed < 2; ++seed) {
        Scenario s; s.name = c.name; s.width = 2084; s.height = 1340; s.fps = 120; s.durationUs = 180 * second; s.capacity = [](uint64_t) { return 300e6; }; s.silentRetries = 2;
        for (uint64_t t = 60 * second; t < 120 * second; t += 2111 * ms) s.pauses.push_back(t);
        s.pauseUs = c.pauseUs; s.holdBytes = c.hold;
        const Result r = simulate(s, 0x5eed + uint64_t(seed) * 7919);
        const double before = r.mean(r.targetMbps, 50 * second, 59 * second);
        int back = -1; for (uint64_t t = 120 * second; t < s.durationUs; t += second) if (r.target(t) >= before * 0.9) { back = int((t - 120 * second) / second); break; }
        char took[16]; if (back < 0) std::snprintf(took, sizeof(took), "never"); else std::snprintf(took, sizeof(took), "%d s", back);
        std::printf("%-32s %5d %7.1f %8.1f %8.1f %8.1f %8s %6d %7.2f %5d %6d %8d %7.0f\n", c.name, seed, before, r.mean(r.targetMbps, 70 * second, 119 * second),
                    r.target(130 * second), r.target(150 * second), took, r.stalls, double(r.stallUs) / 1e6, r.idrs, r.recoveries, r.hitches, r.hitches ? double(r.hitchUs) / 1000 / r.hitches : 0.0);
        // path-pause-v1: the rate holds through the episode and after it, whatever the card holds (the field: about 256 datagrams).
        require(r.mean(r.targetMbps, 70 * second, 119 * second) >= 0.9 * before && back >= 0 && back <= 5 && r.stalls == 0, std::string(c.name) + ": periodic pauses of the path lowered the rate");
      }
    }
    // The desktop's own rate (arrival_frame_rate.hpp). A 1920x1080 stream paced at 120 whose game gives 60 changed
    // pictures a second, full frames, with a tenth of a second at 120 now and then (a window's animation). Three
    // seeds each; the numbers are of 60 to 180 s, the counts summed over the seeds.
    {
      struct Own { const char* name; double linkMbps; int maximumMbps, rule; uint64_t every; };
      struct Sum { double target = 0, arrived = 0, frames = 0, under = 0; int rises = 0, falls = 0, stalls = 0, hitches = 0, dropped = 0, recoveries = 0; };
      const auto run = [](const Own& c) {
        Sum sum;
        for (int seed = 0; seed < 3; ++seed) {
          Scenario s; s.name = c.name; s.width = 1920; s.height = 1080; s.fps = 120; s.gameDemand = 400e6; s.durationUs = 180 * second; s.silentRetries = 2; s.toldRule = c.rule; s.maximum = c.maximumMbps * 1000000;
          s.capacity = [mbps = c.linkMbps](uint64_t) { return mbps * 1e6; };
          s.desktopRate = [every = c.every * second](uint64_t t) { return t % every >= every / 2 && t % every < every / 2 + 100 * ms ? 120.0 : 60.0; };
          const Result r = simulate(s, 0x5eed + uint64_t(seed) * 7919);
          sum.target += r.mean(r.targetMbps, 60 * second, 180 * second) / 3; sum.arrived += r.mean(r.arrivedMbps, 60 * second, 180 * second) / 3; sum.frames += r.framesBetween(60 * second, 180 * second) / 120.0 / 3;
          sum.under += (r.generated ? 100.0 * r.toldUnder / r.generated : 0.0) / 3; sum.rises += r.rises; sum.falls += r.falls; sum.stalls += r.stalls; sum.hitches += r.hitches; sum.dropped += r.lost(60 * second, 180 * second); sum.recoveries += r.recoveries;
        }
        std::printf("%-30s %4llu s %7.1f %8.1f %5.0f%% %7.1f %6.0f%% %6d %6d %6d %8d %8d %6d\n", c.name, (unsigned long long)c.every, sum.target, sum.arrived, 100 * sum.arrived / sum.target, sum.frames, sum.under, sum.rises, sum.falls, sum.stalls, sum.hitches, sum.dropped, sum.recoveries);
        return sum;
      };
      std::printf("%-30s %6s %7s %8s %6s %7s %7s %6s %6s %6s %8s %8s %6s\n", "desktop at 60 of a pacing of 120", "faster", "target", "arrived", "used", "frames", "under", "rises", "falls", "stalls", "hitches", "dropped", "recov");
      // A link far wider than the target's top (100 Mbps), a faster moment every 20 s. Told its pacing, the encoder
      // spends half the target, the bitrate rule sees a stream that does not use it and never raises it. Told the
      // lowest rate that holds everything the stream ever showed, it is the same from the first faster moment on.
      const Sum pacing = run({"300 Mbps, told the pacing", 300, 100, 0, 20}), ever = run({"300 Mbps, all it ever showed", 300, 100, 1, 20}), built = run({"300 Mbps, as built", 300, 100, 2, 20});
      require(pacing.target < 25 && pacing.arrived < 13 && pacing.under == 0, "Told its pacing, a desktop at half of it raised the target (the rule on the desktop's own rate stands on that)");
      require(ever.under < 10 && ever.arrived < 0.6 * ever.target, "Told all it ever showed, a desktop used its target after a faster moment");
      require(built.target >= 95 && built.arrived >= 0.9 * built.target && built.arrived >= 1.6 * ever.arrived && built.arrived >= 5 * pacing.arrived, "As built, a desktop at 60 with a faster moment every 20 s does not use its target");
      require(built.under >= 70 && built.stalls == 0 && built.hitches == 0 && built.dropped == 0, "As built, a desktop at 60 was told its pacing most of the time, or lost pictures on a wide link");
      // Every 5 s: the rate falls no more often than every ten remembered seconds, so half the time is at the pacing.
      const Sum often = run({"300 Mbps, as built", 300, 100, 2, 5});
      require(often.target >= 95 && often.arrived >= 0.5 * often.target && often.arrived >= 5 * pacing.arrived && often.falls <= 3 * 20 && often.stalls == 0, "As built, a faster moment every 5 s was followed down each time, or left the target unused");
      // A link an eighth wider than the target's top (45 and 40 Mbps): each rise is a burst over the budget, and
      // that is what the link has to carry: 202 datagrams lost in these six minutes with a faster moment every
      // 5 s. With runs of eight and thirty-two and no limit on falls it was 4,359.
      const Sum edgeOften = run({"45 Mbps, top 40, as built", 45, 40, 2, 5}), edge = run({"45 Mbps, top 40, as built", 45, 40, 2, 20}), edgeRare = run({"45 Mbps, top 40, as built", 45, 40, 2, 60});
      require(edgeOften.dropped <= 400 && edgeOften.stalls == 0 && edgeOften.hitches <= 4 && edgeOften.arrived >= 0.5 * edgeOften.target, "A faster moment every 5 s cost a link an eighth wider than the target more than 400 datagrams in six minutes");
      require(edge.dropped <= 250 && edge.stalls == 0 && edge.hitches <= 2 && edge.arrived >= 0.9 * edge.target, "A faster moment every 20 s cost a link an eighth wider than the target more than 250 datagrams in six minutes");
      require(edgeRare.dropped <= 150 && edgeRare.stalls == 0 && edgeRare.hitches <= 2 && edgeRare.arrived >= 0.95 * edgeRare.target, "A faster moment every minute cost a link an eighth wider than the target more than 150 datagrams in six minutes");
      // A desktop that delivers its pacing is not touched: the same run with and without the rule, number for number.
      Scenario s; s.name = "a desktop at its pacing"; s.width = 1920; s.height = 1080; s.fps = 120; s.gameDemand = 400e6; s.durationUs = 120 * second; s.silentRetries = 2;
      s.capacity = [](uint64_t) { return 30e6; }; s.desktopRate = [](uint64_t) { return 120.0; };
      s.toldRule = 0; const Result plain = simulate(s, 0x5eed); s.toldRule = 2; const Result ruled = simulate(s, 0x5eed);
      require(ruled.toldUnder == 0 && ruled.rises == 0 && ruled.falls == 0 && ruled.generated == plain.generated && ruled.delivered == plain.delivered && ruled.targetMbps == plain.targetMbps && ruled.arrivedMbps == plain.arrivedMbps && ruled.lostPerSecond == plain.lostPerSecond, "The rule on the desktop's own rate changed a stream whose desktop delivers its pacing");
    }
    // path-edge-v1 (bitrate_controller.hpp): a link that carries less than the stream would use, so the rate is raised
    // into it again and again. "Host 1.1.68": without the rule. Three seeds of 180 s each; the numbers are of 60 to
    // 180 s: target, arrived, frames and the link's queue as means over the seeds, the counts summed over them.
    {
      struct Edge { const char* name; double linkMbps; int topMbps, fps, width, height; double demandMbps; };
      struct Sum { double target = 0, arrived = 0, frames = 0, queue = 0, queue95 = 0, lowest = 1e9; int gaps = 0, hitches = 0, dropped = 0, recoveries = 0, stalls = 0; uint64_t edges = 0, wssUs = 0; };
      const auto run = [](const Edge& c, bool rule) {
        Sum sum;
        for (int seed = 0; seed < 3; ++seed) {
          Scenario s; s.name = c.name; s.width = c.width; s.height = c.height; s.fps = c.fps; s.gameDemand = c.demandMbps * 1e6; s.durationUs = 180 * second; s.silentRetries = 2; s.maximum = c.topMbps * 1000000; s.edgeRule = rule;
          s.capacity = [mbps = c.linkMbps](uint64_t) { return mbps * 1e6; };
          const Result r = simulate(s, 0x5eed + uint64_t(seed) * 7919);
          sum.target += r.mean(r.targetMbps, 60 * second, 180 * second) / 3; sum.arrived += r.mean(r.arrivedMbps, 60 * second, 180 * second) / 3; sum.frames += r.framesBetween(60 * second, 180 * second) / 120.0 / 3;
          sum.queue += r.queueMean() / 3; sum.queue95 += r.queueAt(0.95) / 3; sum.lowest = std::min(sum.lowest, r.lowest(60 * second, 180 * second));
          sum.gaps += r.gaps50; sum.hitches += r.hitchesLate; sum.dropped += r.lost(60 * second, 180 * second); sum.recoveries += r.recoveriesLate; sum.stalls += r.stalls; sum.edges += r.edges; sum.wssUs += r.wssUs;
        }
        std::printf("%-30s %-12s %7.2f %8.2f %7.1f %7d %8d %8d %6d %7.1f %6.0f %7.1f %6llu\n", c.name, rule ? "as built" : "Host 1.1.68", sum.target, sum.arrived, sum.frames, sum.gaps, sum.hitches, sum.dropped, sum.recoveries, sum.queue, sum.queue95, sum.lowest, (unsigned long long)sum.edges);
        return sum;
      };
      std::printf("%-30s %-12s %7s %8s %7s %7s %8s %8s %6s %7s %6s %7s %6s\n", "the edge of a link, 60-180 s x3", "", "target", "arrived", "frames", "50 ms", "hitches", "dropped", "recov", "queue", "p95", "lowest", "backs");
      // At 120 pictures a second and more a frame is small against the queue, and what stands in the round trip is
      // the queue: the push is seen two reports in, long before the queue is full.
      const std::vector<Edge> fast{{"30 Mbps, 1920x1080 at 120", 30, 100, 120, 1920, 1080, 400}, {"30 Mbps, 1264x760 at 144", 30, 100, 144, 1264, 760, 90}, {"60 Mbps, 2084x1340 at 144", 60, 100, 144, 2084, 1340, 90}};
      for (const auto& c : fast) {
        const Sum before = run(c, false), built = run(c, true); const std::string name = c.name;
        require(before.edges == 0 && before.hitches >= 15, name + ": the model no longer shows a Host 1.1.68 pushing into the link again and again");
        require(built.edges > 0 && built.hitches * 4 <= before.hitches && built.dropped * 4 <= before.dropped, name + ": stepping back from the edge did not take three quarters of the hitches and of the loss");
        require(built.target >= before.target && built.arrived >= before.arrived && built.queue <= before.queue && built.wssUs == 0 && built.stalls <= before.stalls, name + ": stepping back from the edge cost rate, queue or picture");
      }
      // At 60 a frame takes 6 to 17 ms of such a link by itself, the round trip reads that as well, and the queue has
      // less room left above what counts as standing: about a third of the hitches stay.
      const std::vector<Edge> slow{{"12 Mbps, 1920x1080 at 60", 12, 100, 60, 1920, 1080, 400}, {"20 Mbps, 1920x1080 at 60", 20, 100, 60, 1920, 1080, 400}};
      for (const auto& c : slow) {
        const Sum before = run(c, false), built = run(c, true); const std::string name = c.name;
        require(before.edges == 0 && built.edges > 0 && built.hitches * 2 <= before.hitches && built.dropped * 2 <= before.dropped, name + ": stepping back from the edge did not halve the hitches and the loss");
        require(built.target >= 0.97 * before.target && built.wssUs == 0 && built.stalls <= before.stalls, name + ": stepping back from the edge cost rate or picture");
      }
      // Shown, with only "no worse" required. A link so narrow that the frame rate rule paces the stream at 30 to 44:
      // a frame's own time is most of what the round trip shows, and the rule finds little. And a link wider than the
      // target's top: the rate is never raised into it.
      const std::vector<Edge> same{{"12 Mbps, 2084x1340 at 144", 12, 100, 144, 2084, 1340, 90}, {"8 Mbps, 2084x1340 at 144", 8, 100, 144, 2084, 1340, 90}, {"42 Mbps, top 40, 1920x1080", 42, 40, 120, 1920, 1080, 400}};
      for (const auto& c : same) {
        const Sum before = run(c, false), built = run(c, true); const std::string name = c.name;
        require(built.hitches <= before.hitches + 6 && built.dropped <= before.dropped * 5 / 4 + 100 && built.target >= 0.95 * before.target && built.wssUs == 0 && built.stalls <= before.stalls + 1, name + ": the rule made a link it gains little on worse");
      }
      // The link widens again (narrow from 40 to 80 s): the gentle way back must not hold the rate at the narrow
      // link's. Seconds until the target is at nine tenths of what it was, per seed.
      struct Widen { const char* name; double wideMbps, narrowMbps; int fps, width, height; double demandMbps; };
      const std::vector<Widen> widen{{"60-25-60, 1264x760 at 144", 60, 25, 144, 1264, 760, 90}, {"60-25-60, 1920x1080 at 60", 60, 25, 60, 1920, 1080, 400}, {"100-30-100, 1920x1080 at 120", 100, 30, 120, 1920, 1080, 400}};
      // Another flow's delay on the same path: 25 ms that build up over half a second, every 3 s or every 7 s. A queue
      // we do not fill looks like one we do while it grows, and a step back for it is rate given away.
      const auto ramp = [](uint64_t everyUs) { return [everyUs](uint64_t at) { const uint64_t in = at % everyUs; return at > 5 * second && in < 500 * ms ? uint64_t(double(in) * 25.0 / 500.0) : uint64_t(0); }; };
      std::printf("%-30s %-12s %-12s %7s %7s %7s %8s %8s %6s\n", "the link widens at 80 s, x3", "", "other flow", "before", "narrow", "after", "back in", "hitches", "backs");
      for (const auto& c : widen) for (const uint64_t every : {uint64_t(0), 7 * second, 3 * second}) {
        int worst[2] = {};
        for (int k = 0; k < 2; ++k) {
          double was = 0, low = 0, after = 0; int hitches = 0; uint64_t edges = 0; char took[32] = ""; size_t at = 0;
          for (int seed = 0; seed < 3; ++seed) {
            Scenario s; s.name = c.name; s.width = c.width; s.height = c.height; s.fps = c.fps; s.gameDemand = c.demandMbps * 1e6; s.durationUs = 130 * second; s.silentRetries = 2; s.edgeRule = k == 1;
            s.capacity = [wide = c.wideMbps, low = c.narrowMbps](uint64_t t) { return (t >= 40 * second && t < 80 * second ? low : wide) * 1e6; };
            if (every) s.foreign = ramp(every);
            const Result r = simulate(s, 0x5eed + uint64_t(seed) * 7919);
            const double before = r.mean(r.targetMbps, 30 * second, 40 * second); int back = 99;
            for (uint64_t t = 80 * second; t < s.durationUs; t += second) if (r.target(t) >= 0.9 * before) { back = int((t - 80 * second) / second); break; }
            worst[k] = std::max(worst[k], back); was += before / 3; low += r.mean(r.targetMbps, 45 * second, 80 * second) / 3; after += r.mean(r.targetMbps, 80 * second, 130 * second) / 3; hitches += r.hitches; edges += r.edges;
            at += size_t(std::snprintf(took + at, sizeof(took) - at, "%s%d", seed ? "/" : "", back));
          }
          std::printf("%-30s %-12s %-12s %7.1f %7.1f %7.1f %6s s %8d %6llu\n", c.name, k ? "as built" : "Host 1.1.68", every ? (every == 3 * second ? "every 3 s" : "every 7 s") : "none", was, low, after, took, hitches, (unsigned long long)edges);
        }
        // Alone on the path the rate is back as soon as before. Beside another flow's delay each of its ramps is one
        // more step back on the way up: the way back takes longer, and that is this rule's cost.
        if (!every) require(worst[1] <= worst[0] + 3, std::string(c.name) + ": the rate came back later after the link widened");
        else require(worst[1] <= 45, std::string(c.name) + ": beside another flow's delay the rate did not come back after the link widened");
      }
      // That delay on a link that carries all the stream asks for: a limit kept from such steps sank under it (tried:
      // 100 to 31 Mbps in two minutes on the 300 Mbps link). Nothing is kept, and the rate stays.
      struct Foreign { const char* name; double linkMbps; int fps, width, height; double demandMbps; std::function<uint64_t(uint64_t)> delay; };
      const std::vector<Foreign> foreign{
        {"60 Mbps, ramps every 3 s", 60, 144, 1264, 760, 90, ramp(3 * second)}, {"60 Mbps, ramps every 7 s", 60, 144, 1264, 760, 90, ramp(7 * second)},
        {"60 Mbps, 20 ms from 60 s on", 60, 144, 1264, 760, 90, [](uint64_t at) { return at > 60 * second ? uint64_t(20 * ms) : uint64_t(0); }},
        {"300 Mbps, ramps every 3 s", 300, 120, 1920, 1080, 400, ramp(3 * second)}};
      std::printf("%-30s %-12s %7s %8s %7s %8s %8s %6s\n", "another flow's delay, 60-130 s x2", "", "target", "arrived", "lowest", "hitches", "dropped", "backs");
      for (const auto& c : foreign) {
        double target[2] = {}, lowest[2] = {1e9, 1e9};
        for (int k = 0; k < 2; ++k) {
          double arrived = 0; int hitches = 0, dropped = 0; uint64_t edges = 0;
          for (int seed = 0; seed < 2; ++seed) {
            Scenario s; s.name = c.name; s.width = c.width; s.height = c.height; s.fps = c.fps; s.gameDemand = c.demandMbps * 1e6; s.durationUs = 130 * second; s.silentRetries = 2; s.edgeRule = k == 1;
            s.capacity = [mbps = c.linkMbps](uint64_t) { return mbps * 1e6; }; s.foreign = c.delay;
            const Result r = simulate(s, 0x5eed + uint64_t(seed) * 7919);
            target[k] += r.mean(r.targetMbps, 60 * second, 130 * second) / 2; arrived += r.mean(r.arrivedMbps, 60 * second, 130 * second) / 2; lowest[k] = std::min(lowest[k], r.lowest(60 * second, 130 * second));
            hitches += r.hitchesLate; dropped += r.lost(60 * second, 130 * second); edges += r.edges;
          }
          std::printf("%-30s %-12s %7.2f %8.2f %7.1f %8d %8d %6llu\n", c.name, k ? "as built" : "Host 1.1.68", target[k], arrived, lowest[k], hitches, dropped, (unsigned long long)edges);
        }
        require(target[1] >= 0.95 * target[0] && lowest[1] >= 0.8 * lowest[0], std::string(c.name) + ": another flow's delay lowered the rate");
      }
    }
    // office-rate-v1 (bitrate_controller.hpp, tile_link_budget.hpp): office work, a stream of bursts. "page": from a
    // page's change until the client has every tile of it, the middle one and 95 %. "full": key frames for a picture
    // the pacer's queue refused.
    {
      officeHeader();
      const auto both = [](const Office& c) { const OfficeSum before = officeRun(c, false); return std::pair{before, officeRun(c, true)}; };
      {  // A path with room for all of it: as it was.
        const auto [before, built] = both({"100 Mbps", 100, 20});
        require(built.target >= 0.98 * before.target && built.lowest >= before.lowest && built.page <= 1.05 * before.page && !built.dropped && !built.backlogKeys, "office, 100 Mbps: the rule made a quiet wide path worse");
      }
      {  // A path of 100 or 30 Mbps and a rate at its floor. Nothing brought it back before: a page took 1.7 s.
        for (const Office& c : {Office{"100 Mbps, from the floor", 100, 2}, Office{"30 Mbps, from the floor", 30, 2}}) {
          const auto [before, built] = both(c); const std::string name = std::string("office, ") + c.name;
          require(before.target < 4 && before.page > 1200, name + ": the model no longer shows a Host 1.1.81 that stays at its floor");
          require(built.target >= 18 && built.early >= 14 && built.page * 4 <= before.page && built.wss == 0, name + ": the pages did not bring the rate back");
        }
      }
      {  // Another flow's jitter, as a phone's radio has it, then a Host short of processor time on top: no loss at all,
         // and a Host 1.1.81 went to the floor for good.
        for (const Office& c : {Office{"jitter 80 ms, scrolls", 100, 20, 1500 * ms, 80 * ms}, Office{"starved 20-80, jitter 80, scrolls", 100, 20, 1500 * ms, 80 * ms, Office::starved, 20 * ms, 80 * ms}}) {
          const auto [before, built] = both(c); const std::string name = std::string("office, ") + c.name;
          require(before.target < 5 && before.lowest < 3 && before.dropped == 0, name + ": the model no longer shows a Host 1.1.81 falling without a loss");
          require(built.target >= 20 && built.lowest >= 8 && built.page * 3 <= before.page && built.wss == 0, name + ": late reports still took the rate down");
        }
      }
      {  // Narrow links: the pages come at the link's rate, and its queue is not filled by every one of them.
        const auto [before, built] = both({"12 Mbps", 12, 20});
        require(before.target < 4 && built.target >= 8.5 && built.target <= 12 && built.page * 2 <= before.page && built.dropped <= before.dropped && built.wss == 0, "office, 12 Mbps: the link was not used, or overrun");
        const auto [was, now] = both({"5 Mbps", 5, 20});
        require(now.target >= was.target && now.target <= 5 && now.page * 2 <= was.page && now.dropped * 2 <= was.dropped && now.backlogKeys * 10 <= was.backlogKeys && now.wss <= was.wss, "office, 5 Mbps: a narrow link's pages did not come sooner, or with more loss");
        const auto [wide, paced] = both({"30 Mbps", 30, 20});
        require(paced.target >= wide.target && paced.page <= 1.05 * wide.page && paced.dropped * 2 <= wide.dropped, "office, 30 Mbps: the pages' bursts still overran the link");
      }
    }
    // path-floor-v1 and path-noise-v1 (bitrate_controller.hpp): a delay that is the path's own, longer from 60 s on or
    // varying all the while, and queues of ours that must not be taken for it.
    {
      longerHeader();
      for (const auto& c : longerCases()) {
        const LongerSum before = longerRun(c, false), built = longerRun(c, true); const std::string name = c.name; const bool own = name.starts_with("own:");
        // With its reports late and lost an older Host had a lower rate before the link narrowed, so less of a queue: only the rule itself is judged.
        if (own && c.reportLossPct > 0) { require(built.floors == 0 && built.later >= 0.95 * before.later && built.wss <= 4, name + ": a queue no cut could drain was taken for the path's delay"); continue; }
        if (own) { require(built.floors == 0 && built.later >= 0.95 * before.later && built.queue95 <= before.queue95 + 60 && built.dropped <= before.dropped * 11 / 10 + 100 && built.stalls <= before.stalls + 1 && built.wss <= before.wss && built.page <= 1.1 * before.page, name + ": a queue of ours was taken for the path's delay"); continue; }
        if (name.find("from the start") != std::string::npos) { require(built.later >= 0.97 * before.later && built.floors == 0, name + ": a long way was made worse"); continue; }
        require(built.floors >= 4 && built.wss == 0, name + ": the longer way was not learned");
        if (c.office) require(before.page >= 900 && built.page * 9 <= before.page * 5 && built.later >= 0.6 * built.before, name + ": pages stayed slow after the way became longer");
        // With a delay that varies by 40 ms too some runs learn it seconds later: 0.69 and 0.98 over 24 runs, 0.59 and 0.9 over these four.
        else if (const bool varies = name.find("jitter") != std::string::npos; c.mbps(0) == c.mbps(100 * second)) require(built.soon >= (varies ? 0.5 : 0.6) * built.before && built.later >= (varies ? 0.85 : 0.95) * built.before && built.arrived >= 1.4 * before.arrived, name + ": the rate stayed down after the way became longer");
        else require(built.later >= 1.5 * before.later, name + ": the rate stayed under the half of the link that was left");
      }
      variedHeader();
      {
        const Varied none{"60 Mbps, none", 60, 60, 90, nullptr}; const VariedSum before = variedRun(none, Rules::before), built = variedRun(none, Rules::built);
        require(built.target >= 0.98 * before.target && built.hitches <= before.hitches + 4 && built.dropped <= before.dropped * 3 / 2 + 1000, "a delay that does not vary: the edge of the link was found less well");
      }
      for (const Varied& c : {Varied{"60 Mbps, 20 ms", 60, 60, 90, jitter(20 * ms, 3)}, Varied{"60 Mbps, 40 ms", 60, 60, 90, jitter(40 * ms, 3)}, Varied{"60 Mbps, 80 ms", 60, 60, 90, jitter(80 * ms, 3)}, Varied{"60 Mbps, 40 ms, quick", 60, 60, 90, quick(40 * ms, 3)}, Varied{"300 Mbps at 120, 40 ms", 120, 300, 400, jitter(40 * ms, 3)}, Varied{"20 Mbps, 40 ms, queue 200 ms", 60, 20, 90, jitter(40 * ms, 3), 200 * ms}}) {
        const VariedSum first = variedRun(c, Rules::noEdge), before = variedRun(c, Rules::before), built = variedRun(c, Rules::built); const std::string name = c.name;
        require(built.target >= 0.75 * std::min(c.mbps, 100.0) && built.target >= 0.94 * first.target && built.target >= 1.2 * before.target, name + ": a delay that varies took the rate down");
      }
    }
    lossyHeader();
    for (const auto& c : lossyCases()) {
      const LossySum none = lossyRun(c, false), built = lossyRun(c, true); const std::string name = c.name;
      require(built.wssUs <= 2 * second && built.stalls <= none.stalls + 1 && built.arrived >= 0.97 * none.arrived, name + ": parity cost the stream its line");
      require(built.median <= 0.8 * none.median && built.p95 <= 0.85 * none.p95 && built.gaps50 * 3 <= none.gaps50 && built.hitches * 2 <= none.hitches + 4, name + ": every loss still cost a round trip");
    }
    flipHeader(); FlipSum all[2];
    for (const auto& c : flipCases()) {
      const FlipSum before = flipRun(c, false), built = flipRun(c, true); const std::string name = c.name;
      require(built.wss == 0, name + ": the stream left UDP");
      require(built.late250 <= before.late250 + 1 && built.late100 <= before.late100 + std::max(6, before.late100 / 5) && built.target >= 0.75 * before.target, name + ": repairs from what the stream left cost it something");
      if (!c.game) for (int k = 0; k < 2; ++k) { const FlipSum& one = k ? built : before; all[k].late100 += one.late100; all[k].late250 += one.late250; all[k].refused += one.refused; all[k].dropped += one.dropped; }
    }
    require(all[1].late100 * 10 <= all[0].late100 * 7 && all[1].late250 * 10 <= all[0].late250 * 7 && all[1].refused * 2 <= all[0].refused, "pages: lost runs of a page still held the picture up");
    if (failures) { std::printf("udp-rate-loop: %d checks FAILED\n", failures); return 1; }
    std::printf("udp-rate-loop: %lld checks passed\n", checks);
    return 0;
  } catch (const std::exception& error) { std::fprintf(stderr, "udp rate loop check failed: %s\n", error.what()); return 1; }
}
