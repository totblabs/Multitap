#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <optional>
#include <span>

// Adaptive ToTBSeamless bitrate (bitrate-adaptive-v1, docs/adaptive-bitrate.md).
// Pure, clock-injected logic: the socket-owning Agent feeds it what entered the
// host send queue, the queue state and the client's arrival feedback; it returns
// a new video target when one should be applied. No I/O, no threads, no clock.
namespace host {
inline constexpr const char* bitrateAdaptiveProtocol = "bitrate-adaptive-v1";
constexpr int legacyMaximumBitrate = 20000000;     // released fixed ceiling
constexpr int adaptiveMaximumBitrate = 100000000;  // = encoderMaximumBitrate
constexpr int adaptiveStartBitrate = 20000000;
constexpr int adaptiveMinimumBitrate = 2000000;
// Host send-queue packet limit of an adaptive session (fixed sessions: 32).
// 100 PCM packets/s made 32 only ~0.2 s of queue, which a 100 Mbps stream
// overflows before any rate change can take effect; bytes stay 8 MiB.
constexpr size_t adaptiveHostQueuePackets = 128;

// Lowest target the controller may give the Microsoft software H.264 MFT at a
// geometry. Measured (encoder_bitrate_test.cpp, Windows 26100): a 4K60 encoder
// started at 8 Mbps, or lowered to 12-14 Mbps under detailed motion, entered a
// state of ~130-155 Mbps output at ~14 dB that a later 100 Mbps target did not
// repair; 0.04 bit per pixel-frame (20 Mbps at 4K60) recovered in every case.
inline int adaptiveBitrateFloor(int width, int height, int fps) {
  if (width <= 0 || height <= 0 || fps <= 0) return adaptiveMinimumBitrate;
  const double value = 0.04 * double(width) * double(height) * double(fps);
  return int(std::clamp(value, double(adaptiveMinimumBitrate), double(legacyMaximumBitrate)));
}

// One client-reported video packet: host PTS and the client's monotonic arrival.
struct BitrateArrival { uint64_t pts = 0; uint64_t arrivalUs = 0; };

class BitrateController {
 public:
  // Tuning (simulated in bitrate_controller_test.cpp).
  static constexpr int64_t overuseExcessUs = 30000;     // standing excess that is congestion
  static constexpr int64_t burstExcessUs = 400000;      // reacts on a single interval
  static constexpr int64_t probeExcessUs = 10000;       // below this the path is clear
  static constexpr uint64_t stableUs = 500000;          // no probing this soon after congestion
  static constexpr uint64_t staleFeedbackUs = 2000000;  // feedback silence while sending video
  static constexpr double probeStep = 1.03, nearProbeStep = 1.006;  // per 100 ms
  static constexpr size_t localPacketLimit = 48, localByteLimit = 4 * 1024 * 1024;  // host queue: 128 / 8 MiB
  static constexpr size_t relayByteLimit = 4 * 1024 * 1024;                          // relay: 8 MiB
  static constexpr double virtualHeadroom = 1.25;
  // UDP loss. Only what NACK could not repair counts: random loss up to 10 % leaves almost
  // none (udp_media_test.cpp simulation), and each datagram given up costs a frame and a
  // recovery or an IDR. So 1 % given up, or loss in every report of the window, is a full
  // queue or a policer. Each report decides over the last 300 ms, with at least this many
  // datagrams. The cut follows the loss: at (1 - loss) the excess is gone, 0.95 leaves
  // room. A spike in one report cuts at most 15 % (a blackout is not capacity).
  static constexpr uint64_t lossWindowUs = 300000;
  static constexpr uint64_t lossMinimumDatagrams = 30;
  static constexpr double lossCut = 0.01, lossDrain = 0.95;
  // The rate that lost is remembered (a policer or a shallow queue gives no delay signal, so
  // probing finds it only by loss, and each datagram given up costs a frame and a recovery).
  // Field 2026-11-20 (a game on a local PC over UDP, a path that carried 35-45 Mbps): probing
  // touched the limit about every 2.5 s (254 recoveries in ten minutes), and once the 30 s
  // "gentle" memory ran out it climbed at 34 %/s to 69-79 Mbps, then 0.6 s freezes came in
  // bursts. Now the rate stays below 97 % of it; a try above it comes after a wait that
  // doubles while the loss keeps coming at the same rate (2 s up to 32 s), climbs gently,
  // and a try that passes it by 5 % without loss moves it up (the path carries more now).
  // Five minutes without loss forget it.
  // What arrived. A datagram given up is reported 60-600 ms after it was lost, and all at once, so
  // the loss share of a report says when to act but little about how far (closed loop,
  // udp_rate_loop_test.cpp: a link that halved under a game was followed in over a second, long
  // enough for the stream to count as silent and leave UDP for its 30 s backoff). The share of what
  // was sent that arrived, over this report and the one before it, says how far: a cut goes to
  // arrivalDrain of it. Two reports in a row under arrivalShort are a path that carries less, not a
  // blip, and are decided at once. Under arrivalBlackout almost nothing arrives: an outage is no
  // capacity, the rate is held for when the path is back. A report needs arrivalMinimumBytes sent
  // to mean anything.
  static constexpr double arrivalShort = 0.8, arrivalDrain = 0.95, arrivalBlackout = 0.1;
  static constexpr double startupShort = 0.5;
  static constexpr uint64_t arrivalMinimumBytes = 30000;
  // path-pause-v1: a pause of the path is one report under arrivalShort followed by one at or above it, with the
  // round trip back within pauseClearUs of its floor (the path has room again: no standing queue). What the path
  // dropped while paused is reported as given up 60-600 ms later; loss reported within pauseLossUs of the pause,
  // while the round trip stays at its floor, is the pause's: it is not cut for, not remembered as a limit, and does
  // not stop probing. Field 2026-11-26/27: a Proxmox host's card stalled 67-87 ms every 2.111 s in episodes of
  // minutes, held about 256 datagrams and dropped the rest. Each pause cut 14 % (one report with loss: the spike
  // rule) and probing gave back 4 % before the next, so a 120 fps game went from 100 to about 45 Mbps and needed
  // 30-60 s after the episode to come back (udp_rate_loop_test.cpp, periodic rows). The pause costs its own
  // frames whatever the rate; a lower rate only lowers the picture. A path that carries less shows as two short
  // reports in a row (shortfall) and a queue as a round trip that stays up: both are cut as before. The short report
  // must be under pauseShare: a probe that overflows a shallow queue also gives one short report followed by a full
  // one, but it drops only the excess (closed loop: at arrivalShort the 8 ms queue was probed into again and again,
  // 273 recoveries against 205; at pauseShare as before).
  static constexpr uint64_t pauseClearUs = 15000, pauseLossUs = 800000;
  static constexpr double pauseShare = 0.6;
  // path-pause-v2: a pause longer than the client's report interval (a wireless adapter that scans is off its
  // channel for about half a second, and again a few seconds later). No report comes for the length of it, then
  // the ones it held come in one burst: the first carries a round trip of about the pause and an arrival share
  // near nothing, the others tell nothing. Field 2026-12-07 (a viewing PC whose adapter scanned every 35 minutes,
  // two pauses of 0.5 s three seconds apart) and closed loop (udp_rate_loop_test.cpp, scan rows): that first report
  // alone took a stream that used its target from 54 to 5.3 Mbps (decide: one interval with an overflow-sized
  // queue, cut to what was delivered, which a pause emptied), the loss reported 0.3 s later was not taken for the
  // pause's (the burst had shifted the short report out of the two that are compared) and became the remembered
  // limit, and the rate needed about 40 s to come back. Now:
  //  - a report that follows pauseGapUs without one, and shows under pauseShare of what was sent over that time as
  //    arrived (or, with too little sent to say, a round trip of half that time), ends a pause: the loss reported
  //    after it is the pause's, and what that report says arrived is neither a rate nor a share of what the path
  //    carries. Reports lost on a working path leave the same hole, but the next one shows what arrived;
  //  - a report that tells nothing leaves the two compared reports standing (the earlier one counts for
  //    arrivalPairUs);
  //  - the round trip of that report, of the ones right behind it and of one after a deep short report is the
  //    pause's own: it is no overflow-sized queue. A queue that stands is still cut when two reports in a row
  //    show it not shrinking.
  static constexpr uint64_t pauseGapUs = 250000, arrivalPairUs = 400000;
  static constexpr double ceilingMargin = 0.97, ceilingRepeat = 1.1, ceilingPassed = 1.05;
  // Only a loss within ceilingRepeat of the limit, either way, is the same limit again (a longer
  // wait): one at a rate far below it is another limit, with the first wait. Closed loop
  // (udp_rate_loop_test.cpp) and field 2026-11-23: after one 300 ms dip the later cuts of the same
  // episode set the limit to the reduced rate, each counted as a repeat and doubled the wait, so
  // a path that carried 58 Mbps stayed at its floor for minutes.
  // A cut to under restoreDeep of the rate before it is as likely a dip as a lasting change, and the
  // only way to know is to try: once the path is clear again the rate goes back to half of that
  // rate at once and on at restoreStep per 100 ms up to restoreShare of it. A cut on the way ends
  // it, and none starts for restoreAgainUs after one that failed (the change lasts: plain probing).
  static constexpr double restoreDeep = 0.7, restoreShare = 0.9, restoreStep = 1.072;
  static constexpr uint64_t restoreAgainUs = 10000000, restoreMemoryUs = 30000000;
  static constexpr uint64_t ceilingWaitFirstUs = 2000000, ceilingWaitLongestUs = 32000000, ceilingMemoryUs = 300000000;
  // path-edge-v1: the edge of the path. A link that carries less than the stream would use is found by raising the
  // rate into it, and each time that ended in loss. Closed loop (udp_rate_loop_test.cpp, "the edge of a link"; a
  // 30 Mbps link with a 40 ms queue under a 1920x1080 game at 120 pictures a second, traced): the gentle climb
  // crosses the link, probing stops once the queue stands probeExcessUs deep, and the rate is then held where it
  // is while the queue grows 3 ms a report. The delay cut comes at overuseExcessUs, when the queue is all but full;
  // the repairs of what it then drops come on top (37.8 Mbps into the 30 Mbps link for one report) and one such
  // push costs about 200 datagrams and a hitch of 110-150 ms. The cut is climbed back in 3 s and nothing of it is
  // kept, so the next push follows: in three runs of two minutes 33 picture gaps of 100 ms and more, 172 of 50 ms,
  // 7,933 datagrams dropped.
  // Now a queue that stands over reports in a row and has grown by edgeGrowUs since the first of them, within
  // edgePushUs of a raise by probing, is that raise's own (the second such report at the earliest): the rate steps
  // back by edgeBack at once and comes back gently up to edgeNear of the rate it left. The same runs: 2 gaps of
  // 100 ms, 20 of 50 ms, 666 datagrams, the mean target 28.3 Mbps where it was 27.4 and the queue's 95th percentile
  // 24 ms where it was 34.
  // "Stands": at or above probeExcessUs and edgeFrameShare of a frame's interval (edgeStandsUs, below).
  // No limit is kept from a step. Tried in the same loop: a remembered limit sank under another flow's delay (a
  // 300 Mbps link whose delay rose 25 ms every 3 s took a 100 Mbps stream to 31 in two minutes), and trims that
  // were held under one kept the rate at a narrow link's after it had widened.
  // Not while the delay read is a pause's own, the encoder does not follow its target, or the stream uses less than
  // its target (no raise of ours fills anything then). The gain is smaller at 60 pictures a second (a third of the
  // hitches stay) and there is none on a link so narrow that the stream is paced at 30-44. The cost: beside another
  // flow's delay that returns every few seconds each of its ramps is one more step back while the rate climbs, so
  // the way back after a link widened took 18-41 s where it took 11-20 s. Simulated; not seen on a real narrow path.
  static constexpr double edgeBack = 0.94, edgeFrameShare = 0.6, edgeNear = 1.05;
  static constexpr int64_t edgeGrowUs = 2000;
  static constexpr uint64_t edgePushUs = 1000000;
  // office-rate-v1: a stream of bursts (UDP only). A desktop at work sends almost nothing, then a page all at once. Field
  // 2026-12-12..19: 8 of 125 streams fell under 6 Mbps and not one came back, one for 48 minutes with a round trip of 33 ms.
  // Closed loop (udp_rate_loop_test.cpp, "office work"): at the floor of a 100 Mbps path a page takes 1.7 s to be whole on
  // the client where it takes 0.2 at 20 Mbps. Four rules written for a stream that uses its target are wrong here:
  //  - The cut for a standing queue goes to what arrived in the last 200 ms. A page that has just begun has hardly
  //    arrived: two late reports took 20 Mbps to the floor at once. A stream of bursts is cut as an idle one (a step, given
  //    back when the queue drains by itself).
  //  - A full pacer queue halved the target. The pacer sends at three times the target and its queue is a share of it, so
  //    a lower target only fills it sooner. While the reports say the path has room nothing is cut (the dropped pictures
  //    still cost a key frame).
  //  - Probing needs a stream that uses 0.7 of its target for half a second, which pages do not. What a burst does show
  //    is better: proofMinimumBytes or more that went out and arrived over 150 ms or more, faster than the target, with no
  //    queue and no loss in the two timed reports after it, is a rate this path carries. The target goes to proofShare
  //    of it, not past the rate that last lost (ceilingMargin).
  //  - Those bursts leave at three times the target whatever the path carries: on a 12 Mbps link each page lost datagrams.
  //    When a burst faster than the target comes short and is lost, or leaves a queue of overuseExcessUs, the pace goes to
  //    what arrived (pace). Every clean burst after a wait raises it by paceStep; the wait doubles with every failure, as
  //    for the rate that lost.
  // Not for a stream that uses paceSteady of its target over two seconds (a game, a video): its rules are the ones above.
  static constexpr double proofShare = 0.9; static constexpr uint64_t proofMinimumBytes = 40000, proofSpanUs = 150000;
  static constexpr double paceOwn = 3, paceRoom = 1.25, paceStep = 1.15, paceBack = 0.9, paceDeepest = 0.4, paceBurst = 1.3, paceSteady = 0.8;
  static constexpr uint64_t paceWaitFirstUs = 10000000, paceWaitLongestUs = 160000000, paceMemoryUs = 300000000, paceAgainUs = 400000;

  // path-floor-v1: a delay that stands and is not our queue (UDP only). The floor the round trip is measured against rises by
  // 2 ms a second, so that a queue is not learned as the path's own. A path that becomes longer by 80 ms all at once (another
  // route, a VPN, a phone that leaves a wireless network, another flow that fills the link) then reads as a queue for forty
  // seconds, and each cut finds it still standing: GitHub's Windows with a line of 40 ms each way put into a running stream,
  // 2026-12-20: 23.7 to 2.7 Mbps and 30 pictures a second on a line without a limit or a loss.
  // A queue of ours answers to what we send. While it stands the link is full: what arrives is what the link carries,
  // whatever we send, and its depth stays the same only if we send just that. So: floorSpans spans of floorSpanUs in a row,
  // each with its least round trip within floorFlat of the first one's (floorFlatMostUs at most), no loss, nearly everything
  // arrived, and one in which floorVaried times as much arrived a second as in another: that is no queue of ours. The floor goes there at once, and the cuts made for it are given back (those of
  // an application-limited stream whole, the others as after a dip: restoring). A shorter path shows at once, as before.
  static constexpr uint64_t floorSpanUs = 500000; static constexpr size_t floorSpans = 3, floorSpansMost = 8;
  static constexpr double floorFlat = 0.12, floorVaried = 1.25, floorArrived = 0.9; static constexpr int64_t floorFlatUs = 5000, floorFlatMostUs = 40000;

  // path-noise-v1: a round trip that varies by itself (a phone's radio, a busy wireless network; UDP only). The rules above
  // read every delay over the floor as a queue. Closed loop (udp_rate_loop_test.cpp, "a delay that varies"): a delay new
  // every 100 ms, up to 40 ms and mostly little of it, took a video on a 300 Mbps link from 98 to 26 Mbps (path-edge-v1
  // stepped back from a queue that was not there, again and again), and up to 80 ms took one on a 60 Mbps link to 5.
  // How much it varies: a queue of ours only shrinks as fast as the link outruns what is sent, so a delay that falls from one
  // report to the next while nothing was lowered for noiseQuietUs is not ours. The noiseRank-th largest such fall among the
  // last noiseSpanUs (one pause of the path is one fall) is added to what counts as a standing queue, up to noiseMostUs.
  static constexpr uint64_t noiseQuietUs = 600000, noiseSpanUs = 4000000; static constexpr size_t noiseRank = 4;
  static constexpr int64_t noiseLeastUs = 10000, noiseMostUs = 60000; static constexpr size_t noiseReports = 4;

  BitrateController(int start, int maximum, int fps = 60)
      : maximum_(std::clamp(maximum, adaptiveMinimumBitrate, adaptiveMaximumBitrate)), floor_(adaptiveMinimumBitrate), fps_(std::clamp(fps, 1, 240)) {
    target_ = std::clamp(double(start), double(floor_), double(maximum_)); published_ = int(target_);
  }
  int target() const { return published_; }
  int maximum() const { return maximum_; }
  int floor() const { return floor_; }
  bool encoderLimited() const { return encoderLimited_; }
  // path-pause-v1: pauses of the path seen, and the datagrams given up to them (not cut for).
  uint64_t pauses() const { return pauses_; }
  uint64_t pauseLost() const { return pauseLost_; }
  // path-edge-v1: how often the rate stepped back from a queue its own raise was filling.
  uint64_t edges() const { return edges_; }
  // false: without that rule, as a Host before 1.1.69 (udp_rate_loop_test.cpp compares the two).
  void pathEdge(bool on) { edge_ = on; }
  // office-rate-v1: false: without its rules, as a Host before 1.1.82 (udp_rate_loop_test.cpp compares the two).
  void officeRate(bool on) { office_ = on; }
  // path-floor-v1: how often a standing delay was taken for the path's own; false: never, as a Host before 1.1.88.
  uint64_t floors() const { return floors_; }
  double floorRoseMs() const { return double(floorRoseUs_) / 1000; }
  void pathFloor(bool on) { floorRule_ = on; }
  // path-noise-v1: how far the round trip varies by itself (ms); false: not asked, as a Host before 1.1.88.
  double noiseMs() const { return double(noiseUs_) / 1000; }
  void pathNoise(bool on) { noiseRule_ = on; }
  // How often a burst raised the target, how often the pace of bursts was lowered to what the path carried, and how
  // often the pacer's queue was full on a path with room (nothing cut).
  uint64_t proofs() const { return proofs_; }
  uint64_t pacings() const { return pacings_; }
  uint64_t backlogs() const { return backlogs_; }
  // The rate bursts may leave at (bits a second); 0: the pacer's own (udp_media.hpp, pacerFactor = paceOwn).
  int pace(uint64_t nowUs) const { return pace_ > 0 && !steady(nowUs) ? int(std::min(1e9, std::max(pace_, paceRoom * target_))) : 0; }
  // Standing one-way queueing delay after the host send queue (ms), or -1.
  double standingDelayMs(uint64_t nowUs) const { return delayAtUs_ && nowUs - delayAtUs_ <= 2000000 ? double(standingDelayUs_) / 1000 : -1; }
  double deliveredKbps() const { return delivered() / 1000; }
  double standingExcessMs() const { return double(standingExcessUs_) / 1000; }

  // The encoder geometry of a (new) media epoch; the floor follows it. `lowest`: the capture
  // paces this stream's frames between that rate and `fps` as the target allows
  // (path_frame_rate.hpp), so the floor is the lowest rate's and the target can follow a path
  // that carries less than the stream's own rate needs. 0: the stream keeps its rate.
  std::optional<int> geometry(int width, int height, int fps, int lowest = 0) {
    requestedFps_ = fps_ = std::clamp(fps, 1, 240);
    floor_ = std::min(adaptiveBitrateFloor(width, height, lowest > 0 ? std::min(lowest, fps_) : fps_), maximum_);
    target_ = std::clamp(target_, double(floor_), double(maximum_));
    idleRestore_ = std::min(idleRestore_, double(maximum_));
    return publish(true);
  }
  // The rate the capture paces frames at now: a frame's usual size is the target over it.
  void paced(int fps) { fps_ = std::clamp(fps, 1, 240); }
  // Independent outputs (bitrate-adaptive-tracks-v1): the floor is the sum of
  // the outputs' own floors (each encoder's limit holds at its own geometry).
  std::optional<int> geometryFloor(int floor, int fps) {
    requestedFps_ = fps_ = std::clamp(fps, 1, 240);
    floor_ = std::clamp(floor, adaptiveMinimumBitrate, maximum_);
    target_ = std::clamp(target_, double(floor_), double(maximum_));
    idleRestore_ = std::min(idleRestore_, double(maximum_));
    return publish(true);
  }
  // A media packet entered the host send queue. `tile` = lossless tile payload
  // (kind 1, not encoder output). Video packets are remembered for feedback.
  void sent(uint64_t nowUs, bool video, uint16_t epoch, uint64_t pts, size_t bytes, bool tile = false) {
    drain(nowUs);
    // The virtual link has 25 % headroom over the steady send rate: at exactly
    // the target a burst's backlog would never drain while CBR continues.
    const double rate = virtualHeadroom * target_ + audioRate(nowUs);
    vqUs_ = std::min(3e6, vqUs_ + double(bytes) * 8 * 1e6 / std::max(rate, 1.0));
    if (!video) { push(audio_, nowUs, bytes); return; }
    if (!firstVideoUs_) firstVideoUs_ = nowUs;
    push(video_, nowUs, bytes);
    const bool burst = !tile && double(bytes) > 4 * target_ / 8 / fps_;
    // Bursts (IDR, page change) are content, not encoder overshoot.
    if (!tile && !burst) push(encoded_, nowUs, bytes);
    if (burst) burstUntilUs_ = std::max(burstUntilUs_, nowUs + uint64_t(vqUs_) + 1600000);
    sent_.push_back({nowUs, pts, uint32_t(std::min<size_t>(bytes, UINT32_MAX)), uint32_t(std::min(vqUs_, 4e9)), epoch});
    while (sent_.size() > 1024 || (!sent_.empty() && nowUs - sent_.front().atUs > 4000000)) sent_.pop_front();
  }
  // Host send queue state: age of the oldest queued packet (including a write
  // still in progress), queued bytes and packets. Guards the overflow that ends
  // the session (adaptiveHostQueuePackets / 8 MiB), and a queue our own bursts
  // do not explain.
  std::optional<int> local(uint64_t nowUs, uint64_t oldestAgeUs, size_t queuedBytes, size_t queuedPackets) {
    drain(nowUs);
    const bool fullBytes = queuedBytes >= localByteLimit;
    const bool full = queuedPackets >= localPacketLimit || fullBytes;
    const bool aged = double(oldestAgeUs) > vqUs_ + 150000;
    // While application-limited, an aged or packet-full queue is a stalled
    // write (100 audio packets/s reach the packet limit in ~0.4 s), not ours
    // to fix: a lower target does not change what a mostly idle desktop
    // sends, and what was written during the stall is no capacity measure
    // (in the field such cuts took 52 Mbps to the 2.7 Mbps floor). A
    // queue filling with bytes still is.
    if ((fullBytes || ((full || aged) && !limited(nowUs))) && nowUs - lastEmergencyUs_ >= 150000) emergency(nowUs, rate(written_, nowUs, 150000));
    return publish();
  }
  // A WebSocket write of `bytes` completed: while the queue is backed up this
  // is the host uplink's real rate.
  void written(uint64_t nowUs, size_t bytes) { drain(nowUs); push(written_, nowUs, bytes); }
  // Client feedback for one interval: video arrivals of `epoch`, all media
  // bytes received, the interval and the relay's own queue toward the client.
  std::optional<int> feedback(uint64_t nowUs, uint16_t epoch, std::span<const BitrateArrival> frames, uint64_t receivedBytes, uint64_t intervalUs, uint64_t relayQueuedBytes) {
    drain(nowUs);
    lastFeedbackUs_ = nowUs;
    if (intervalUs >= 10000 && intervalUs <= 5000000) { delivered_.push_back({intervalUs, receivedBytes}); while (delivered_.size() > 5) delivered_.pop_front(); }
    struct Match { int64_t raw; uint32_t vqUs; };
    Match matches[64]; size_t count = 0;
    for (const auto& frame : frames) {
      if (count == 64) break;
      for (auto at = sent_.rbegin(); at != sent_.rend(); ++at)
        if (at->pts == frame.pts && at->epoch == epoch) { matches[count++] = {int64_t(frame.arrivalUs) - int64_t(at->atUs), at->vqUs}; break; }
    }
    for (size_t n = 0; n < count; ++n) baseline(nowUs, matches[n].raw);
    bool informative = false;
    if (count) {
      int64_t delay = std::numeric_limits<int64_t>::max(), excess = delay;
      for (size_t n = 0; n < count; ++n) {
        const int64_t d = std::max<int64_t>(0, matches[n].raw - baseline_);
        delay = std::min(delay, d); excess = std::min(excess, d - int64_t(matches[n].vqUs));
      }
      standingDelayUs_ = delay; standingExcessUs_ = std::max<int64_t>(0, excess); delayAtUs_ = nowUs; informative = true;
    }
    // The relay's queue toward the client predicts the delay of packets that
    // have not arrived yet (feedback about a growing queue is itself delayed).
    // It drains at least at the virtual link rate (an idle desktop delivers
    // little, which is no capacity measure), consistent with the virtual queue.
    const double drainRate = std::max({recentDelivered(), virtualHeadroom * target_ + audioRate(nowUs), 1e6});
    relayExcessUs_ = std::max<int64_t>(0, int64_t(double(relayQueuedBytes) * 8e6 / drainRate - vqUs_));
    if (relayQueuedBytes >= relayByteLimit && nowUs - lastEmergencyUs_ >= 300000) { emergency(nowUs); return publish(); }
    return decide(nowUs, informative || relayExcessUs_ > overuseExcessUs);
  }
  // udp-media-v1: media changed path, and neither path's delay or delivery says
  // anything about the other (a round trip here, an arrival clock there).
  void pathChanged() {
    buckets_.clear(); delivered_.clear(); written_.clear(); baselineValid_ = false; delayAtUs_ = 0; overuseRuns_ = 0;
    standingDelayUs_ = standingExcessUs_ = relayExcessUs_ = previousExcessUs_ = cutDelayUs_ = 0;
    undoUntilUs_ = 0; limitedPending_ = false;
    losses_.clear(); lossSeenUs_ = lossCutUs_ = lossHoldUs_ = 0; lossCutFraction_ = spikeBase_ = 0; lossStuck_ = false;
    lossCeiling_ = 0; lossCeilingAtUs_ = ceilingTryAtUs_ = 0; ceilingWaitUs_ = ceilingWaitFirstUs;
    udpAtUs_ = 0; firstShort_ = false; openingArrival_ = 0; openingAtUs_ = 0; arrival_[0] = arrival_[1] = {}; restoreRate_ = 0; restoreAtUs_ = restoreFailedUs_ = 0; restoreJumped_ = false;
    proofRate_ = 0; proofClear_ = 0; proofSpan_ = proofBytes_ = 0; pace_ = 0; recent_[0] = recent_[1] = recent_[2] = 0; paceShortUs_ = paceFailedUs_ = paceTryUs_ = paceHoldUs_ = 0; paceWaitUs_ = paceWaitFirstUs; paceClear_ = 0; paceUsed_ = false;
    pauseAtUs_ = 0; edgeRuns_ = 0; edgeBeforeUs_ = edgeFirstUs_ = 0; raisedUs_ = edgeRateAtUs_ = 0; edgeRate_ = 0;
    stands_.clear(); standRate_ = 0; falls_.clear(); noiseUs_ = 0; readUs_ = -1;
  }
  // One UDP FEEDBACK: the round trip (0 when it echoed no TAIL) and the datagrams
  // received and given up since the last. TAIL skips the pacer, so its round trip
  // above its own floor is network queue alone, with no virtual queue to subtract.
  // A repaired datagram is no loss here: only what the deadline gave up on counts.
  // arrivedBytes / sentBytes: the wire bytes of the datagrams the client counted, and what the
  // sender put on the wire since the last report (0, 0 from a caller that does not know: then
  // only the counts decide, as before).
  // lateUs: how long this report may have waited on this PC before it was read (the sender's thread did not run). That
  // much of the round trip is not shown to be the path's, so it is no queue; the floor is learned from the whole.
  std::optional<int> udpFeedback(uint64_t nowUs, uint64_t rttUs, uint64_t received, uint64_t lost, uint64_t arrivedBytes = 0, uint64_t sentBytes = 0, uint64_t lateUs = 0) {
    drain(nowUs);
    lastFeedbackUs_ = nowUs;
    // This report and the one before it that told something: what was sent and what of it arrived.
    const uint64_t interval = udpAtUs_ ? nowUs - udpAtUs_ : 0; bool told = false;
    // The first report has no known interval. Keep only a hint, never
    // a rate. It expires at the next report, even an uninformative one.
    const bool opening = firstShort_ && interval <= arrivalPairUs;
    firstShort_ = !udpAtUs_ && rttUs && sentBytes >= arrivalMinimumBytes &&
      double(arrivedBytes) >= arrivalBlackout * double(sentBytes) && double(arrivedBytes) < startupShort * double(sentBytes);
    // path-pause-v2 (above): no report for pauseGapUs. What arrived over the gap is no rate the path carries and no
    // share of what it can: the report that ends it is left out of both.
    // Reports that were lost on a path that works leave the same hole in time, but the one after them says most of
    // what was sent arrived, and on time. A pause's first report counts the whole gap as sent and at most one
    // interval of it as arrived; when too little was sent to say, it is late by the pause.
    const bool gap = interval >= pauseGapUs && interval <= 5000000 &&
      (sentBytes >= arrivalMinimumBytes ? double(arrivedBytes) < pauseShare * double(sentBytes) : rttUs >= interval / 2);
    if ((arrivedBytes || sentBytes) && interval >= 10000 && !gap && interval <= 5000000) {
      delivered_.push_back({interval, arrivedBytes}); while (delivered_.size() > 5) delivered_.pop_front();
      if (sentBytes >= arrivalMinimumBytes) { arrival_[0] = arrival_[1]; arrival_[1] = {sentBytes, std::min(arrivedBytes, sentBytes), nowUs}; told = true; }
    }
    udpAtUs_ = nowUs;
    const auto shareOf = [](const Arrival& a) { return a.sent ? double(a.arrived) / double(a.sent) : -1.0; };
    const bool before = arrival_[0].sent && nowUs - arrival_[0].atUs <= arrivalPairUs;
    const double share = told ? double((before ? arrival_[0].arrived : 0) + arrival_[1].arrived) / double((before ? arrival_[0].sent : 0) + arrival_[1].sent) : -1;
    // On a narrow link the queue can already be full at the first RTT
    // sample. Two severe shortfalls and a confirmed loss are sufficient;
    // only the second (timed) report sizes the cut.
    const bool openingLoss = opening && told && rttUs && lost && received + lost >= lossMinimumDatagrams &&
      share >= arrivalBlackout && share < startupShort;
    const bool shortfall = openingLoss || (told && before && shareOf(arrival_[0]) < arrivalShort && shareOf(arrival_[1]) < arrivalShort);
    const bool blackout = told && share < arrivalBlackout;
    if (rttUs) { baseline(nowUs, int64_t(rttUs)); standingDelayUs_ = standingExcessUs_ = std::max<int64_t>(0, int64_t(rttUs) - baseline_ - (office_ ? int64_t(lateUs) : 0)); delayAtUs_ = nowUs; }
    if (noiseRule_ && rttUs) varying(nowUs, rttUs);
    if (floorRule_) standing(nowUs, rttUs != 0, gap || lost || interval > 5000000, interval, sentBytes, std::min(arrivedBytes, sentBytes));
    // path-edge-v1: reports in a row whose queue stands (edgeStandsUs) and does not shrink by a tenth; the first
    // one's depth is kept for how far it grew since. A report that echoed no TAIL says nothing either way.
    if (rttUs) {
      const int64_t stands = noiseUs_ ? calmUs_ : standingExcessUs_;
      if (stands >= edgeStandsUs() && (!edgeRuns_ || stands * 10 >= edgeBeforeUs_ * 9)) { if (!edgeRuns_) edgeFirstUs_ = stands; ++edgeRuns_; }
      else edgeRuns_ = 0;
      edgeBeforeUs_ = stands;
    }
    const bool clear = !rttUs || standingExcessUs_ <= int64_t(pauseClearUs);
    // A pause shows as the gap (v2), and as a deep short report followed by a full one with the round trip back at
    // its floor (v1). One pause may show as both: it is counted once.
    const bool shown = told && before && shareOf(arrival_[0]) < pauseShare && shareOf(arrival_[1]) >= arrivalShort && clear;
    if (gap || shown) { if (!pauseAtUs_ || nowUs - pauseAtUs_ > arrivalPairUs) ++pauses_; pauseAtUs_ = nowUs; }
    // The report that ends the gap is short and late by the pause itself.
    const bool pauseLoss = lost && pauseAtUs_ && nowUs - pauseAtUs_ <= pauseLossUs && !shortfall && (gap || (clear && !blackout));
    if (pauseLoss) pauseLost_ += lost;
    if (lost && !pauseLoss) lossSeenUs_ = nowUs;
    losses_.push_back({nowUs, received, pauseLoss ? 0 : lost});
    while (nowUs - losses_.front().atUs > lossWindowUs) losses_.pop_front();
    // From the first report with loss on, so clean reports before it do not dilute it, unless
    // that leaves too few datagrams to mean anything.
    uint64_t total = 0, given = 0, all = 0; size_t lossy = 0;
    for (const auto& report : losses_) { all += report.received + report.lost; if (report.lost || given) { total += report.received + report.lost; given += report.lost; lossy += report.lost != 0; } }
    if (total < lossMinimumDatagrams) total = all;
    const double fraction = total >= lossMinimumDatagrams ? double(given) / double(total) : 0;
    // 2 s without loss, or far more of it than the cut was made for: a new episode.
    if (lossStuck_ && (nowUs - lossSeenUs_ >= 2000000 || fraction > 1.25 * lossCutFraction_)) lossStuck_ = false;
    if (!lossy) spikeBase_ = 0;  // the spike left the window
    if (given && (openingLoss || fraction >= lossCut || lossy >= 3) && nowUs >= lossHoldUs_ && !encoderLimited_ && !lossStuck_) {
      const auto cut = [&](double base, double lowest) {
        cutting(true);
        // How far: the share that arrives now where the caller says it, else the share reported lost.
        const double factor = std::clamp(told ? share * arrivalDrain : (1 - fraction) * lossDrain, lowest, 0.95);
        target_ = std::clamp(std::min(target_, base * factor), double(floor_), double(maximum_));
        // The initial setting has never been delivered. After two short
        // reports and confirmed loss, only the timed report gives a rate
        // to recover toward. A clear path can still probe beyond it.
        double prior = base;
        if (openingLoss) {
          prior = std::min(base, double(arrivedBytes) * 8e6 / double(interval));
          openingArrival_ = prior;
          openingAtUs_ = nowUs;
        }
        remember(nowUs, prior);
        restoring(nowUs, prior);
        lastOveruseUs_ = nowUs; congestionVideo_ = target_; congestionAtUs_ = nowUs;  // probing comes back gently around it
        return publish();
      };
      // One report with loss: a blackout as likely as an overload, so at most 15 % now. A
      // second one decides from the rate before this cut, which is what it still reports.
      // (Two short reports in a row are no blip: that is decided now, like a second report.)
      // Almost nothing arrives: an outage, whatever its reports say. At most that 15 %, once.
      if (blackout || (lossy < 2 && !shortfall)) { if (!spikeBase_) { spikeBase_ = target_; return cut(target_, 0.85); } }
      // Loss at the level a cut did not lower is the path's own (a radio, an outage), not our
      // rate: more cuts would only ratchet down to the floor. It holds the rate (no probing
      // either) until the loss stops. Much more loss than that is a new event.
      else {
        // A large drop in capacity can leave the queue full even after
        // the first cut. Similar loss alone does not prove a radio fault
        // when two reports still come up short of the reduced target.
        const double deliveredNow = recentDelivered();
        const bool stillOver = shortfall && rttUs && standingExcessUs_ >= 2 * probeExcessUs &&
          deliveredNow > 0 && deliveredNow < arrivalShort * target_;
        lossStuck_ = !stillOver && lossCutUs_ && nowUs - lossCutUs_ < 3000000 && fraction >= 0.8 * lossCutFraction_ && fraction <= 1.25 * lossCutFraction_;
        if (!lossStuck_) {
          const double base = spikeBase_ ? spikeBase_ : target_;
          // The cut shows in what the client reports a window and a round trip later: decide
          // again only on reports after it.
          lossCutUs_ = nowUs; lossCutFraction_ = fraction; losses_.clear(); spikeBase_ = 0;
          lossHoldUs_ = holdUntilUs_ = nowUs + std::max<uint64_t>(lossWindowUs + 2 * (rttUs ? rttUs : 50000), 400000);
          return cut(base, 0.3);
        }
      }
    }
    if (office_ && told && interval) pacing(nowUs, double(sentBytes) * 8e6 / double(interval), double(std::min(arrivedBytes, sentBytes)) * 8e6 / double(interval), rttUs != 0, lost != 0);
    if (office_ && !gap && interval) proven(nowUs, interval, std::min(arrivedBytes, sentBytes), rttUs != 0, lost != 0);
    // The round trip of this report is the pause's own: the report that ends a gap, the ones right behind it, and
    // one that follows a deep short report.
    return decide(nowUs, rttUs != 0, gap || (pauseAtUs_ && nowUs - pauseAtUs_ <= arrivalPairUs) || (told && before && shareOf(arrival_[0]) < pauseShare));
  }
  // The UDP pacer refused video: the overflow guard of local(), with no written
  // rate to bound it (the broker channel carries only control now).
  std::optional<int> udpBacklog(uint64_t nowUs) {
    drain(nowUs);
    if (office_ && clearPath(nowUs)) { ++backlogs_; return publish(); }  // our own burst: a lower target would only fill it sooner
    if (nowUs - lastEmergencyUs_ >= 150000) emergency(nowUs);
    return publish();
  }
  // Periodic check without feedback (call at least every second while sending).
  std::optional<int> tick(uint64_t nowUs) {
    drain(nowUs);
    const bool sending = !video_.empty() && nowUs - video_.back().atUs <= staleFeedbackUs;
    const uint64_t silentSince = lastFeedbackUs_ ? lastFeedbackUs_ : firstVideoUs_ ? firstVideoUs_ + 1000000 : 0;
    if (sending && silentSince && nowUs - silentSince > staleFeedbackUs && nowUs - lastStaleUs_ >= 1000000) {
      // Silence measures nothing either way: the rate from before it is kept for a clear report.
      lastStaleUs_ = nowUs; cutting(false); target_ = std::max(double(floor_), target_ * 0.85);
    }
    overshoot(nowUs);
    return publish();
  }

 private:
  struct Sent { uint64_t atUs, pts; uint32_t bytes, vqUs; uint16_t epoch; };
  struct Bytes { uint64_t atUs; size_t bytes; };
  struct Bucket { uint64_t index; int64_t minimum; };
  static void push(std::deque<Bytes>& window, uint64_t nowUs, size_t bytes) { window.push_back({nowUs, bytes}); }
  static double rate(const std::deque<Bytes>& window, uint64_t nowUs, uint64_t spanUs) {
    size_t total = 0; for (auto at = window.rbegin(); at != window.rend() && nowUs - at->atUs < spanUs; ++at) total += at->bytes;
    return double(total) * 8 * 1e6 / double(spanUs);
  }
  double audioRate(uint64_t nowUs) const { return audio_.empty() ? 0 : rate(audio_, nowUs, 2000000); }
  double delivered() const {
    uint64_t interval = 0, bytes = 0; for (const auto& [span, received] : delivered_) { interval += span; bytes += received; }
    return interval >= 200000 ? double(bytes) * 8 * 1e6 / double(interval) : 0;
  }
  // The last ~200 ms: during congestion this is the bottleneck rate now.
  double recentDelivered() const {
    uint64_t interval = 0, bytes = 0;
    for (auto at = delivered_.rbegin(); at != delivered_.rend() && interval < 150000; ++at) { interval += at->first; bytes += at->second; }
    return interval >= 150000 ? double(bytes) * 8 * 1e6 / double(interval) : delivered();
  }
  // Virtual queue: the delay our own sending would see on a link 25 % faster
  // than the video target (plus audio). It drains in real time.
  void drain(uint64_t nowUs) {
    if (vqAtUs_ && nowUs > vqAtUs_) vqUs_ = std::max(0.0, vqUs_ - double(nowUs - vqAtUs_));
    vqAtUs_ = std::max(vqAtUs_, nowUs);
    for (auto* window : {&video_, &audio_, &encoded_, &written_}) while (!window->empty() && nowUs - window->front().atUs > 2000000) window->pop_front();
  }
  // Clock offset + base path delay: 10 s windowed minimum of arrival - enqueue,
  // falling at once, rising at most 2 ms per second (clock drift, route change)
  // so a standing queue is not learned as the baseline.
  void baseline(uint64_t nowUs, int64_t raw) {
    const uint64_t index = nowUs / 1000000;
    if (buckets_.empty() || buckets_.back().index != index) buckets_.push_back({index, raw}); else buckets_.back().minimum = std::min(buckets_.back().minimum, raw);
    while (buckets_.front().index + 10 < index) buckets_.pop_front();
    int64_t window = std::numeric_limits<int64_t>::max(); for (const auto& bucket : buckets_) window = std::min(window, bucket.minimum);
    if (!baselineValid_ || window <= baseline_) baseline_ = window;
    else baseline_ = std::min(window, baseline_ + int64_t(double(nowUs - baselineAtUs_) * 0.002));
    baselineValid_ = true; baselineAtUs_ = nowUs;
  }
  // Application-limited: a mostly idle desktop sends far below the target.
  bool limited(uint64_t nowUs) const { return rate(video_, nowUs, 500000) < 0.7 * target_; }
  // Called before every cut. One made while application-limited changes nothing
  // that is sent and measures no capacity, so the rate from before the first
  // such cut is kept: a clear path gives it back (decide), also to a desktop
  // that stays idle and therefore never probes. In the field an idle desktop
  // that sat through three minutes of stalls came back at 2.4 of 17.5 Mbps.
  // A cut with evidence (loss, a queue our own sending filled) ends that.
  void cutting(bool evidence) {
    proofRate_ = 0; proofSpan_ = proofBytes_ = 0;  // what was seen before a cut proves nothing after it
    if (!evidence) { idleRestore_ = std::max(idleRestore_, target_); return; }
    // A confirmed cut supersedes any tentative delay cut. When the new
    // rate drains the queue, restoring the old one would overflow it again.
    idleRestore_ = 0; undoUntilUs_ = 0; limitedPending_ = false;
  }
  // A loss cut at `lost` (the rate that lost): the same limit again waits twice as long
  // for its next try, a new one starts over.
  void remember(uint64_t nowUs, double lost) {
    const bool again = lossCeiling_ > 0 && nowUs - lossCeilingAtUs_ < ceilingMemoryUs && lost <= ceilingRepeat * lossCeiling_ && lost * ceilingRepeat >= lossCeiling_;
    ceilingWaitUs_ = again ? std::min(2 * ceilingWaitUs_, ceilingWaitLongestUs) : ceilingWaitFirstUs;
    lossCeiling_ = lost; lossCeilingAtUs_ = nowUs; ceilingTryAtUs_ = nowUs + ceilingWaitUs_;
  }
  // After every cut: one below restoreDeep of the rate before it arms the way back (decide); one
  // made while that way back was being taken ends it.
  void restoring(uint64_t nowUs, double before) {
    if (restoreRate_ > 0 && restoreJumped_) { restoreRate_ = 0; restoreFailedUs_ = nowUs; return; }
    if (target_ >= restoreDeep * before || (restoreFailedUs_ && nowUs - restoreFailedUs_ < restoreAgainUs)) return;
    restoreRate_ = std::max(restoreRate_, before); restoreAtUs_ = nowUs; restoreJumped_ = false;
  }
  // How far the round trip varies by itself (above, noiseQuietUs). Every timed report.
  void varying(uint64_t nowUs, uint64_t rttUs) {
    const int64_t fell = readUs_ < 0 ? 0 : readUs_ - standingExcessUs_; readUs_ = standingExcessUs_;
    while (!falls_.empty() && nowUs - falls_.front().atUs > noiseSpanUs) falls_.pop_front();
    if (fell > 0 && nowUs - lastOveruseUs_ > noiseQuietUs + 2 * rttUs) falls_.push_back({nowUs, fell});
    int64_t top[noiseRank] = {};
    for (const auto& one : falls_) { int64_t value = one.byUs; for (auto& kept : top) if (value > kept) std::swap(value, kept); }
    noiseUs_ = top[noiseRank - 1] < noiseLeastUs ? 0 : std::min(noiseMostUs, top[noiseRank - 1]);
    least_[leastAt_++ % noiseReports] = standingExcessUs_; calmUs_ = standingExcessUs_;
    if (noiseUs_) for (const int64_t value : least_) calmUs_ = std::min(calmUs_, value);
  }
  // Is the delay that stands our queue (above, floorSpanUs)? Every report.
  void standing(uint64_t nowUs, bool timed, bool broken, uint64_t interval, uint64_t sent, uint64_t arrived) {
    if (broken || (timed && standingExcessUs_ <= overuseExcessUs)) { stands_.clear(); if (!broken) standRate_ = 0; return; }
    if (stands_.empty() && !timed) return;
    if (!stands_.empty() && nowUs - stands_.back().fromUs >= floorSpanUs) {
      const auto& first = stands_.front(); const auto& last = stands_.back();
      if (last.least == std::numeric_limits<int64_t>::max() || std::abs(last.least - first.least) > std::clamp(int64_t(floorFlat * double(first.least)), floorFlatUs, floorFlatMostUs)) stands_.erase(stands_.begin(), stands_.end() - 1);
      if (stands_.back().least == std::numeric_limits<int64_t>::max()) stands_.clear();
      if (stands_.size() >= floorSpans) {
        double most = 0, fewest = std::numeric_limits<double>::max(); uint64_t out = 0, in = 0; int64_t least = std::numeric_limits<int64_t>::max();
        for (const auto& span : stands_) { const double carried = double(span.arrived) / double(std::max<uint64_t>(span.tookUs, 1)); most = std::max(most, carried); fewest = std::min(fewest, carried); out += span.sent; in += span.arrived; least = std::min(least, span.least); }
        if (out && most >= floorVaried * fewest && double(in) >= floorArrived * double(out)) {
          floorRoseUs_ = least; baseline_ += least; buckets_.assign(1, Bucket{nowUs / 1000000, baseline_}); ++floors_;
          standingDelayUs_ = standingExcessUs_ = std::max<int64_t>(0, standingExcessUs_ - least);
          readUs_ = -1; for (auto& value : least_) value = std::max<int64_t>(0, value - least);
          if (standRate_ > target_ && !limitedPending_) { restoreRate_ = std::max(restoreRate_, standRate_); restoreAtUs_ = nowUs; restoreFailedUs_ = 0; restoreJumped_ = false; congestionVideo_ = 0; }
          stands_.clear(); standRate_ = 0; return;
        }
        if (stands_.size() > floorSpansMost) stands_.pop_front();
      }
    }
    if (stands_.empty() || nowUs - stands_.back().fromUs >= floorSpanUs) stands_.push_back({nowUs, std::numeric_limits<int64_t>::max(), 0, 0, 0});
    auto& span = stands_.back(); span.tookUs += interval; span.sent += sent; span.arrived += arrived; if (timed) span.least = std::min(span.least, standingExcessUs_);
  }
  // The last reports say the path has room: heard lately, no loss for a second, no standing queue.
  bool clearPath(uint64_t nowUs) const {
    return udpAtUs_ && nowUs - udpAtUs_ < pauseGapUs && standingExcessUs_ < probeExcessUs && (!lossSeenUs_ || nowUs - lossSeenUs_ >= 1000000);
  }
  // A stream that uses its target second after second (a game, a video) has no bursts of its own.
  bool steady(uint64_t nowUs) const { return rate(video_, nowUs, 2000000) >= paceSteady * target_; }
  // The pace of bursts (above, paceOwn). Every report that told something: what was sent and what arrived in it, as rates.
  void pacing(uint64_t nowUs, double sentRate, double arrivedRate, bool timed, bool lost) {
    recent_[0] = recent_[1]; recent_[1] = recent_[2]; recent_[2] = arrivedRate;
    const double own = paceOwn * target_, now = pace_ > 0 ? std::min(own, std::max(pace_, paceRoom * target_)) : own;
    const bool queued = timed && standingExcessUs_ >= probeExcessUs;
    // Only what left faster than the target is the pace's doing.
    if (!steady(nowUs) && sentRate > paceBurst * target_ && sentRate > 1.1 * arrivedRate && (queued || arrivedRate < arrivalShort * sentRate)) paceShortUs_ = nowUs;
    const bool burst = paceShortUs_ && nowUs - paceShortUs_ < pauseLossUs;
    if (burst && (lost || (timed && standingExcessUs_ >= (pace_ > 0 ? probeExcessUs : overuseExcessUs)))) {
      if (nowUs < paceHoldUs_) return;  // the last step shows a round trip later
      paceWaitUs_ = paceFailedUs_ && nowUs - paceFailedUs_ < paceMemoryUs ? std::min(2 * paceWaitUs_, paceWaitLongestUs) : paceWaitFirstUs;
      pace_ = std::clamp(std::max({recent_[0], recent_[1], recent_[2]}), paceDeepest * now, paceBack * now);
      paceFailedUs_ = nowUs; paceTryUs_ = nowUs + paceWaitUs_; paceHoldUs_ = nowUs + paceAgainUs; paceClear_ = 0; paceUsed_ = false; ++pacings_;
      return;
    }
    if (pace_ <= 0) return;
    if (nowUs - paceFailedUs_ >= paceMemoryUs) { pace_ = 0; return; }
    if (lost || queued) { paceUsed_ = false; return; }
    // A burst at about this pace, and two timed reports after it without a queue or a loss: room for a little more.
    if (paceUsed_ && timed && ++paceClear_ >= 2) { paceUsed_ = false; if (nowUs >= paceTryUs_) pace_ = now * paceStep; }
    if (sentRate >= 0.7 * now && !paceUsed_) { paceUsed_ = true; paceClear_ = 0; }
  }
  // What a burst proves (above, proofShare). `carried`: what arrived, at most what was sent, over this interval.
  void proven(uint64_t nowUs, uint64_t interval, uint64_t carried, bool timed, bool lost) {
    if (lost || (timed && standingExcessUs_ >= probeExcessUs)) proofRate_ = 0;
    if (proofRate_ > 0 && timed && ++proofClear_ >= 2) {
      double next = std::min(double(maximum_), proofShare * proofRate_); proofRate_ = 0;
      // The rate that lost stays the probing's to pass (remember).
      if (lossCeiling_ > 0 && nowUs - lossCeilingAtUs_ < ceilingMemoryUs) next = std::min(next, ceilingMargin * lossCeiling_);
      if (next > target_ && nowUs >= holdUntilUs_ && !encoderLimited_ && clearPath(nowUs)) { target_ = next; ++proofs_; if (target_ >= idleRestore_) idleRestore_ = 0; }
    }
    const uint64_t span = interval + proofSpan_, bytes = carried + proofBytes_;
    proofSpan_ = interval; proofBytes_ = carried;
    if (lost || span < proofSpanUs || bytes < proofMinimumBytes || steady(nowUs)) return;
    const double rate = double(bytes) * 8e6 / double(span);
    if (proofShare * rate > target_ && rate > proofRate_) { proofRate_ = rate; proofClear_ = 0; }
  }
  // Overflow guard: at most half, and below what the backed-up leg carries.
  void emergency(uint64_t nowUs, double carried = 0) {
    lastEmergencyUs_ = lastOveruseUs_ = nowUs; holdUntilUs_ = nowUs + 500000;
    // An encoder already emitting far above its target would not follow.
    if (encoderLimited_) return;
    cutting(!limited(nowUs));
    double next = target_ * 0.5;
    if (carried > 0) next = std::min(next, 0.8 * carried - audioRate(nowUs));
    target_ = std::clamp(next, double(floor_), double(maximum_));
  }
  // The encoder emitting far above its target cannot be slowed by cutting it
  // further (content at the MFT's quantiser limit); cuts would only push it
  // toward the measured degenerate state. Hold and follow its real output.
  void overshoot(uint64_t nowUs) {
    if (!firstVideoUs_ || nowUs - firstVideoUs_ < 2000000) return;
    const double output = rate(encoded_, nowUs, 2000000);
    if (output > 1.5 * target_ && target_ < maximum_) {
      if (!overshootSinceUs_) overshootSinceUs_ = nowUs;
      if (nowUs - overshootSinceUs_ >= 2000000) { encoderLimited_ = true; limitedUntilUs_ = nowUs + 5000000; target_ = std::min(double(maximum_), std::max(target_, output / 1.3)); overshootSinceUs_ = nowUs; }
    } else {
      overshootSinceUs_ = 0;
      if (encoderLimited_ && nowUs >= limitedUntilUs_ && output < 1.2 * target_) encoderLimited_ = false;
    }
  }
  // `paused` (udpFeedback): this interval's delay is a pause's own, so it alone is no overflow-sized queue.
  std::optional<int> decide(uint64_t nowUs, bool informative, bool paused = false) {
    overshoot(nowUs);
    if (!informative) return publish();  // no delay evidence this interval: hold
    const int64_t excess = std::max(standingExcessUs_, relayExcessUs_);
    // Congestion grows the queue interval over interval; a stall (Wi-Fi scan,
    // retransmission) leaves one that already shrinks and drains on its own.
    const bool growing = excess * 10 >= previousExcessUs_ * 9;
    previousExcessUs_ = excess;
    const bool over = excess > overuseExcessUs + noiseUs_ && growing;
    overuseRuns_ = over ? overuseRuns_ + 1 : 0;
    if (excess <= overuseExcessUs) { cutDelayUs_ = 0; limitedPending_ = false; }
    // Spurious-cut undo: a link stall looks like a capacity drop for its first
    // ~150 ms. If, right after the cut, the path delivers MORE than the previous
    // send rate while the queue shrinks, the cut was not needed: restore it.
    if (undoUntilUs_ && nowUs >= undoUntilUs_) undoUntilUs_ = 0;
    // A cut made while application-limited never changed what we send, so a
    // queue that drains anyway was not ours (a stall, another flow): undo it.
    const bool undo = limitedCut_ ? excess <= overuseExcessUs : recentDelivered() >= 1.1 * (undoTarget_ + audioRate(nowUs));
    if (undoUntilUs_ && !growing && undo) {
      target_ = undoTarget_; congestionVideo_ = undoCongestion_; congestionAtUs_ = undoCongestionAtUs_;
      if (target_ >= idleRestore_) idleRestore_ = 0;
      undoUntilUs_ = 0; cutDelayUs_ = 0; overuseRuns_ = 0; holdUntilUs_ = nowUs + 200000;
      return publish();
    }
    // Two consecutive growing intervals; an overflow-sized queue on one.
    if ((overuseRuns_ >= 2 || (over && excess > burstExcessUs && !paused)) && nowUs >= holdUntilUs_) {
      lastOveruseUs_ = nowUs; overuseRuns_ = 0;
      if (restoreRate_ > 0 && restoreJumped_) { restoreRate_ = 0; restoreFailedUs_ = nowUs; }
      // After a cut the queue drains for a while; cut again only if it is not
      // shrinking (one reaction per congestion event, not per interval).
      if (cutDelayUs_ && excess < cutDelayUs_ * 85 / 100) { cutDelayUs_ = excess; holdUntilUs_ = nowUs + 200000; return publish(); }
      if (!encoderLimited_) {
        // Application-limited (an idle desktop sends far below the target):
        // the path delivered only what we sent, which is no capacity measure;
        // cutting to it dropped a stream to the geometry floor (2.7 Mbps) after
        // one delay spike. Step down instead: a real bottleneck
        // below even this rate keeps cutting until we are no longer limited.
        // A queue that drains anyway restores the rate before the series.
        limitedCut_ = limited(nowUs) || (office_ && udpAtUs_ && !steady(nowUs));  // office-rate-v1: a page just begun
        cutting(!limitedCut_);
        if (standRate_ <= 0) standRate_ = target_;
        if (limitedCut_ && !limitedPending_) limitedRestore_ = target_;
        limitedPending_ = limitedCut_;
        undoTarget_ = limitedCut_ ? limitedRestore_ : target_; undoCongestion_ = congestionVideo_; undoCongestionAtUs_ = congestionAtUs_; undoUntilUs_ = nowUs + (limitedCut_ ? 3000000 : 1000000);
        // A growing queue: the last ~200 ms delivered is the bottleneck rate,
        // unless a stall emptied it (then at most half the ~500 ms rate).
        const double audio = audioRate(nowUs), recent = recentDelivered(), capacity = std::max(recent, 0.5 * delivered());
        // Below the bottleneck rate by enough to drain the unexplained queue in ~1 s.
        const double drainFactor = std::clamp(1 - double(excess) / 1000000, 0.4, 0.95);
        double next = target_ * 0.85;
        if (capacity > 0 && !limitedCut_) next = std::min(next, capacity * drainFactor - audio);
        target_ = std::clamp(next, double(floor_), double(maximum_));
        if (capacity > 0 && !limitedCut_ && recent >= 0.5 * delivered()) { congestionVideo_ = std::max(double(floor_), capacity - audio); congestionAtUs_ = nowUs; }
      }
      cutDelayUs_ = std::max<int64_t>(excess, 1);
      holdUntilUs_ = nowUs + uint64_t(std::clamp(double(excess), 300000.0, 1000000.0));
      return publish();
    }
    // path-edge-v1 (above): the queue our own raise is filling. One step back for one raise, at once; the way back to
    // the rate it left is the gentle one.
    if (edge_ && edgeRuns_ && (noiseUs_ ? calmUs_ : excess) >= edgeFirstUs_ + edgeGrowUs && raisedUs_ && nowUs - raisedUs_ <= edgePushUs && nowUs >= holdUntilUs_ && !encoderLimited_ && !paused && !limited(nowUs)) {
      cutting(true);
      edgeRate_ = target_; edgeRateAtUs_ = nowUs;
      target_ = std::clamp(edgeBack * target_, double(floor_), double(maximum_));
      lastOveruseUs_ = nowUs; edgeRuns_ = 0; raisedUs_ = 0; ++edges_;
      return publish();
    }
    const uint64_t elapsed = lastProbeUs_ ? std::min<uint64_t>(200000, nowUs - lastProbeUs_) : 100000;
    lastProbeUs_ = nowUs;
    // UDP: any datagram given up in the last second is no room to probe into.
    const bool lossy = lossSeenUs_ && nowUs - lossSeenUs_ < 1000000;
    // At 60 fps a whole frame takes longer than the 10 ms probe
    // threshold. Start holding raises sooner, without cutting. Keep the
    // original room to probe when pacing below the requested rate, at
    // low frame rates where a frame itself looks queued, and at high Hz.
    const bool fullRate = fps_ == requestedFps_ && fps_ >= 50 && fps_ <= 100;
    auto probeLimit = probeExcessUs;
    if (edge_ && udpAtUs_ && fullRate) {
      probeLimit /= 2;
      // A small standing queue can refill a narrow path during startup.
      // Leave room to recover below the rates reached before later cuts.
      // Once throughput has doubled, allow more variation between frames.
      const bool recovering = target_ < restoreShare * lossCeiling_ || target_ < edgeBack * edgeRate_;
      if (!recovering && openingArrival_ > 0 && nowUs - openingAtUs_ < ceilingMemoryUs &&
          target_ >= 0.85 * openingArrival_) {
        probeLimit = probeExcessUs / (target_ > 2 * openingArrival_ ? 3 : 4);
      }
    }
    if (nowUs < holdUntilUs_ || nowUs - lastOveruseUs_ < stableUs || nowUs < burstUntilUs_ || encoderLimited_ || excess >= probeLimit || lossy) return publish();
    // The path is clear here. Cuts made while application-limited took a rate there was no
    // evidence against (cutting): it is back at once, before the next picture needs it.
    if (idleRestore_ > target_) { target_ = idleRestore_; idleRestore_ = 0; return publish(); }
    const double used = rate(video_, nowUs, 500000);
    if (used < 0.7 * target_) return publish();  // application-limited: no evidence above it
    // The way back after a deep cut (restoring): the path is clear here, so it was a dip unless the try says otherwise.
    if (restoreRate_ > 0 && (nowUs - restoreAtUs_ > restoreMemoryUs || target_ >= restoreShare * restoreRate_)) restoreRate_ = 0;
    if (restoreRate_ > 0) {
      const double step = target_ * std::pow(restoreStep, double(elapsed) / 100000);
      target_ = std::min({double(maximum_), restoreShare * restoreRate_, std::max(step, restoreJumped_ ? 0.0 : 0.5 * restoreRate_)});
      restoreJumped_ = true;
      if (lossCeiling_ > 0 && target_ >= ceilingPassed * lossCeiling_) { lossCeiling_ = 0; ceilingWaitUs_ = ceilingWaitFirstUs; }  // a limit the episode's later cuts left under it
      if (target_ >= idleRestore_) idleRestore_ = 0;
      return publish();
    }
    // Gentle only around the last congestion rate; past it the path changed.
    bool gentle = congestionVideo_ > 0 && nowUs - congestionAtUs_ < 30000000 && target_ >= 0.9 * congestionVideo_ && target_ <= 1.15 * congestionVideo_;
    // path-edge-v1: and around the rate last stepped back from, up to edgeNear of it. A link's edge is not passed by
    // that much without its queue standing again; a rate that is, was stepped back from for another flow's delay.
    if (edgeRate_ > 0 && nowUs - edgeRateAtUs_ < 30000000 && target_ >= 0.9 * edgeRate_ && target_ <= edgeNear * edgeRate_) gentle = true;
    // The rate that lost (remember): below it until the next try, then gently past it.
    if (lossCeiling_ > 0 && nowUs - lossCeilingAtUs_ >= ceilingMemoryUs) { lossCeiling_ = 0; ceilingWaitUs_ = ceilingWaitFirstUs; }
    double cap = 0;
    if (lossCeiling_ > 0) {
      if (nowUs < ceilingTryAtUs_) cap = ceilingMargin * lossCeiling_;
      else if (target_ >= ceilingMargin * lossCeiling_) gentle = true;
    }
    double next = target_ * std::pow(gentle ? nearProbeStep : probeStep, double(elapsed) / 100000);
    if (cap > 0) next = std::min(next, std::max(cap, target_));  // holds, never lowers
    const double before = target_;
    target_ = std::min({double(maximum_), next, std::max(target_, 1.5 * used)});
    if (target_ > before) raisedUs_ = nowUs;  // path-edge-v1: a queue that grows right after this is this raise's
    // A try that passed it by 5 % without loss: the path carries more now; the next limit is new.
    if (lossCeiling_ > 0 && target_ >= ceilingPassed * lossCeiling_) { lossCeiling_ = target_; ceilingWaitUs_ = ceilingWaitFirstUs; ceilingTryAtUs_ = nowUs; }
    if (target_ >= idleRestore_) idleRestore_ = 0;
    return publish();
  }  std::optional<int> publish(bool force = false) {
    const int value = int(std::lround(target_));
    const bool boundary = (value == floor_ || value == maximum_) && value != published_;
    if (value != published_ && (force || boundary || std::abs(value - published_) >= published_ / 50)) { published_ = value; return value; }
    return std::nullopt;
  }
  int maximum_, floor_, fps_, requestedFps_ = fps_, published_ = 0;
  double target_ = 0, vqUs_ = 0, congestionVideo_ = 0;
  uint64_t vqAtUs_ = 0, firstVideoUs_ = 0, lastFeedbackUs_ = 0, delayAtUs_ = 0, baselineAtUs_ = 0;
  uint64_t holdUntilUs_ = 0, lastOveruseUs_ = 0, lastProbeUs_ = 0, lastEmergencyUs_ = 0, lastStaleUs_ = 0, burstUntilUs_ = 0;
  uint64_t congestionAtUs_ = 0, overshootSinceUs_ = 0, limitedUntilUs_ = 0, undoUntilUs_ = 0, undoCongestionAtUs_ = 0;
  struct Loss { uint64_t atUs, received, lost; };
  std::deque<Loss> losses_;  // UDP FEEDBACK of the last lossWindowUs
  uint64_t lossSeenUs_ = 0, lossCutUs_ = 0, lossHoldUs_ = 0; double lossCutFraction_ = 0, spikeBase_ = 0; bool lossStuck_ = false;
  double lossCeiling_ = 0; uint64_t lossCeilingAtUs_ = 0, ceilingTryAtUs_ = 0, ceilingWaitUs_ = ceilingWaitFirstUs;
  double restoreRate_ = 0; uint64_t restoreAtUs_ = 0, restoreFailedUs_ = 0; bool restoreJumped_ = false;  // restoring
  struct Arrival { uint64_t sent = 0, arrived = 0, atUs = 0; };
  uint64_t udpAtUs_ = 0; Arrival arrival_[2];  // udpFeedback: the last two reports that told something
  bool firstShort_ = false;
  double openingArrival_ = 0;
  uint64_t openingAtUs_ = 0;
  uint64_t pauseAtUs_ = 0, pauses_ = 0, pauseLost_ = 0;  // path-pause-v1: the last pause; pauses and the datagrams given up to them
  // path-edge-v1: reports in a row with a standing queue, the queue of the last and of the first of them, the last raise by probing.
  // A frame takes its own time through the path's narrowest link and the TAIL behind it waits for part of that: at
  // 30-60 pictures a second on a narrow link the round trip reads 10-17 ms above its floor with no queue behind it.
  int64_t edgeStandsUs() const { return std::max<int64_t>(probeExcessUs, int64_t(edgeFrameShare * 1e6 / fps_)) + noiseUs_ / 4; }
  int edgeRuns_ = 0; int64_t edgeBeforeUs_ = 0, edgeFirstUs_ = 0; uint64_t raisedUs_ = 0, edges_ = 0, edgeRateAtUs_ = 0; double edgeRate_ = 0; bool edge_ = true;
  // office-rate-v1.
  bool office_ = true; double proofRate_ = 0; int proofClear_ = 0; uint64_t proofSpan_ = 0, proofBytes_ = 0, proofs_ = 0, pacings_ = 0, backlogs_ = 0;
  double pace_ = 0, recent_[3] = {};  // recent_: the arrived rates of the last three reports
  uint64_t paceShortUs_ = 0, paceFailedUs_ = 0, paceTryUs_ = 0, paceHoldUs_ = 0, paceWaitUs_ = paceWaitFirstUs; int paceClear_ = 0; bool paceUsed_ = false;
  // path-floor-v1: spans of a standing delay (the least of it, what was sent and arrived), the rate before the cuts for it.
  struct Stand { uint64_t fromUs; int64_t least; uint64_t tookUs, sent, arrived; };  // tookUs: what its reports cover, longer after one that was lost
  std::deque<Stand> stands_; double standRate_ = 0; uint64_t floors_ = 0; int64_t floorRoseUs_ = 0; bool floorRule_ = true;
  // path-noise-v1: falls of the delay nothing of ours explains, the last reading (-1: none).
  struct Fall { uint64_t atUs; int64_t byUs; };
  std::deque<Fall> falls_; int64_t noiseUs_ = 0, readUs_ = -1, least_[noiseReports] = {}, calmUs_ = 0; size_t leastAt_ = 0; bool noiseRule_ = true;
  double undoTarget_ = 0, undoCongestion_ = 0, limitedRestore_ = 0, idleRestore_ = 0;
  int64_t standingDelayUs_ = 0, standingExcessUs_ = 0, relayExcessUs_ = 0, previousExcessUs_ = 0, cutDelayUs_ = 0, baseline_ = 0;
  int overuseRuns_ = 0;
  bool baselineValid_ = false, encoderLimited_ = false, limitedCut_ = false, limitedPending_ = false;
  std::deque<Sent> sent_;
  std::deque<Bytes> video_, audio_, encoded_, written_;
  std::deque<std::pair<uint64_t, uint64_t>> delivered_;
  std::deque<Bucket> buckets_;
};
}
