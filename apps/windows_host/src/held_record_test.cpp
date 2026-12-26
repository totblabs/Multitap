// host-held-v1 (held_record.hpp): the pure parts of the Host's own stand-still records, and the rule that keeps a
// relayed stream's display "ready" when only the publication's tick is old (the field case of 2026-12-08).
#include "held_record.hpp"
#include "service_loop_guard.hpp"
#include "native_display_activation.hpp"
#include "resource_sampler.hpp"
#include <iostream>
#include <vector>
#include <stdexcept>
#include <thread>
using namespace host;
namespace {
int checks = 0;
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); ++checks; }
using Row = HeldGate::Row;

// One row at once, then one a minute at most; what got none is counted, and the next row carries the longest.
void gate() {
  HeldGate held;
  require(held.held(4800, 1000, 4700, 3) == std::optional<Row>(Row{4800, 4700, 3, 0}), "The first wait got no row, or not its own numbers");
  require(!held.held(2000, 2000) && !held.held(9000, 30000, 8000, 7) && !held.held(3000, 60999, 1, 1), "A second row came within the minute");
  // 61000 is the minute after the row of 1000: this wait is written with the longest of the three before it.
  require(held.held(1600, 61000, 5, 2) == std::optional<Row>(Row{9000, 8000, 7, 3}), "The row after the minute lost what was left out, or its longest wait");
  require(!held.held(1700, 61001), "The minute did not start again at the second row");
  require(held.held(1800, 121000, 9, 4) == std::optional<Row>(Row{1800, 9, 4, 1}), "A later row kept numbers of an earlier one");
  // Equal waits: the later one's part is kept (it is as long). Values past 32 bits are held at the largest.
  HeldGate equal(10);
  require(equal.held(5, 0, 1, 1).has_value() && !equal.held(7, 1, 1, 1) && equal.held(7, 20, 2, 2) == std::optional<Row>(Row{7, 2, 2, 1}), "An equal wait did not replace the one before it");
  HeldGate large;
  require(large.held(uint64_t(UINT32_MAX) + 5, 0, uint64_t(UINT32_MAX) + 9, 6) == std::optional<Row>(Row{UINT32_MAX, UINT32_MAX, 6, 0}), "A value past 32 bits wrapped");
  // A window of its own.
  HeldGate fast(500);
  require(fast.held(1, 0).has_value() && !fast.held(1, 499) && fast.held(1, 500).has_value(), "The gate's window is not the one it was given");
}

// The relay: two seconds without a packet from the worker while the stream is live, and whose time it was.
void relay() {
  using Gap = RelayGapWatch::Gap;
  RelayGapWatch watch;
  // Before the video starts nothing is a gap, however long, and the first live packet has no live one before it.
  require(!watch.arrived(1000, false) && !watch.arrived(9000, false), "A gap before the stream's video was counted");
  watch.handed(9001);
  require(!watch.arrived(20000, true), "The first live packet was measured against the start");
  watch.handed(20001);
  require(!watch.arrived(20016, true), "An ordinary packet was a gap");
  watch.handed(20017);
  require(!watch.arrived(22015, true), "A gap under two seconds was counted");
  watch.handed(22016);
  // Exactly two seconds, with a millisecond of handing: nothing came (or the relay did not run).
  require(watch.arrived(24015, true) == std::optional<Gap>(Gap{2000, 1}), "Two seconds without a packet were missed, or the relay's own time is wrong");
  // The relay itself waited 4.7 of 4.8 s while handing the packet on.
  watch.handed(28715);
  require(watch.arrived(28815, true) == std::optional<Gap>(Gap{4800, 4700}), "The time the relay spent handing a packet on was not told");
  // No `handed` for the packet before (it cannot happen in the loop; the watch must not invent time): none of it.
  require(watch.arrived(31815, true) == std::optional<Gap>(Gap{3000, 0}), "Handing time was made up from an older packet");
  // What the relay waited in: the longest step of that packet, not the last one and not one of the packet before.
  watch.handed(31816);
  require(!watch.arrived(31900, true), "An ordinary packet was a gap");
  watch.did(RelayStep::control, 31950);
  watch.did(RelayStep::send, 35850);
  watch.did(RelayStep::commands, 35900);
  watch.handed(35900);
  require(watch.arrived(35901, true) == std::optional<Gap>(Gap{4001, 4000, RelayStep::send}), "The step the relay waited in was not told");
  watch.handed(35901);
  require(watch.arrived(38901, true) == std::optional<Gap>(Gap{3000, 0, RelayStep::none}), "A step of an earlier packet was told");
  watch.did(RelayStep::clipboard, 38902);
  watch.handed(38902);
  require(watch.arrived(41000, true) == std::optional<Gap>(Gap{2099, 1, RelayStep::clipboard}), "The step and the time do not go together");
  watch.handed(41000);
  require(!watch.arrived(41001, true), "An ordinary packet was a gap");
  // What the relay calls says it to the watch of its own thread, and nothing on any other.
  {
    RelayGapWatch own;
    const uint64_t now = relayMillis();
    require(!own.arrived(now - 5000, true), "A first packet was a gap");
    {
      const RelayWatching watching(own);
      std::thread([] { relayDid(RelayStep::sendQueue); }).join();
      relayDid(RelayStep::sendUdp);
      relayDid(RelayStep::send);
    }
    relayDid(RelayStep::commands);
    own.handed(now);
    const auto gap = own.arrived(now + 1, true);
    require(gap && gap->step == RelayStep::sendUdp && gap->handingMs == 5000, "A step of another thread, or of none, was noted");
  }
  // A stream that is no longer live, and the next one, start clean.
  watch.handed(41002);
  require(!watch.arrived(50000, false) && !watch.arrived(60000, true), "A gap was measured across a stream that was not live");
}

// The loop: which part made a pass slow, and a wait that came back late.
void pass() {
  using Slow = ServiceLoopPass::Slow;
  ServiceLoopPass loop;
  // First pass: no wait before it, whatever the clock says.
  require(!loop.woke(50000, 0), "The first pass had a late wait");
  loop.part(ServiceLoopPart::marker, 50001); loop.part(ServiceLoopPart::nativeDisplay, 50003); loop.part(ServiceLoopPart::capabilities, 50004);
  require(!loop.ended(50004), "An ordinary pass was slow");
  // The wait asked a second and took 1.01: not late. Then a pass of 3.2 s, 3.1 of them in the display part.
  require(!loop.woke(51014, 1000), "An ordinary wait was late");
  loop.part(ServiceLoopPart::marker, 51015); loop.part(ServiceLoopPart::autologon, 51015); loop.part(ServiceLoopPart::nativeDisplay, 54115);
  loop.part(ServiceLoopPart::sessionChange, 54200); loop.part(ServiceLoopPart::boot, 54214);
  require(loop.ended(54214) == std::optional<Slow>(Slow{3200, 3100, ServiceLoopPart::nativeDisplay}), "A slow pass was missed, or its slowest part is wrong");
  // The slowest part is of this pass only.
  require(!loop.woke(55214, 1000), "A wait of exactly what was asked was late");
  loop.part(ServiceLoopPart::marker, 55214); loop.part(ServiceLoopPart::connection, 56713); loop.part(ServiceLoopPart::capabilities, 56714);
  require(loop.ended(56714) == std::optional<Slow>(Slow{1500, 1499, ServiceLoopPart::connection}), "A pass of exactly the limit was missed, or it kept a part of the pass before");
  // A signal ends the wait early: never late. A pass just under the limit: not slow.
  require(!loop.woke(56800, 1000), "A wait a signal ended early was late");
  loop.part(ServiceLoopPart::marker, 58299);
  require(!loop.ended(58299), "A pass under the limit was slow");
  // The wait: asked 1000, back after 2499 is not late (1499 over), after 2500 it is, and it says how late.
  require(!loop.woke(60798, 1000), "A wait 1499 ms over was late");
  require(!loop.ended(60798), "An empty pass was slow");
  require(loop.woke(63298, 1000) == std::optional<uint64_t>(1500), "A wait 1500 ms over was not late, or not by that much");
  require(!loop.ended(63298), "An empty pass was slow");
  require(loop.woke(69098, 1000) == std::optional<uint64_t>(4800), "A wait 4.8 s over was not told as that");
  // A late wait is not a slow pass: the pass is measured from when the wait came back.
  loop.part(ServiceLoopPart::marker, 69100);
  require(!loop.ended(69100), "The time of a late wait was counted into the pass after it");
  // Two parts as slow as each other: the first of them is named.
  require(!loop.woke(70100, 1000), "An ordinary wait was late");
  loop.part(ServiceLoopPart::autologon, 70900); loop.part(ServiceLoopPart::maintenance, 71700);
  require(loop.ended(71700) == std::optional<Slow>(Slow{1600, 800, ServiceLoopPart::autologon}), "Of two equally slow parts the later one was named");
}

// An idle stale report is rechecked after publication without repeating the connection request.
// The two idle rechecks and the sender run on independent clocks. A snapshot
// that stays old through both reads may recover before an early resource ping.
// Measure first READY publication, not just cache age at individual sends.
enum class Load { flat, cpuStep, memoryStep, moving };
struct IdleRun {
  int64_t firstReady = -1, firstEarly = -1;
  int checks = 0, reads = 0, samples = 0, updates = 0;
  std::vector<int64_t> beats;
};
IdleRun idlePublication(Load load, int recoverySecond) {
  using namespace std::chrono;
  const auto start = steady_clock::time_point{} + hours(1);
  auto now = start, sampled = now - hostResourceSampleInterval, beat = now - hostHeartbeatInterval;
  auto pass = start + seconds(1);
  ResourceReportPolicy resources;
  ResourceReading reading; reading.cpuCount = 4; reading.memoryUsed = 50; reading.memoryTotal = 100;
  NativeLeaseRecheck lease; NativeActivationGate gate; HostHeartbeatCapabilities report;
  IdleRun run;
  const auto elapsed = [&] { return duration_cast<milliseconds>(now - start).count(); };
  const auto snapshot = [&](steady_clock::time_point at) {
    const uint64_t stamp = 100000 + duration_cast<milliseconds>(at - start).count();
    const uint64_t tick = at < start + seconds(recoverySecond) ? 100000 - nativeDisplaySnapshotMaxAgeMs - 1 : stamp;
    const auto value = JsonParser::parse(R"({"schema":1,"provider":"libvirtualdisplay-1.6.4","servicePid":42,"generation":1,"deviceInstanceId":"ROOT\\DISPLAY\\0001","leaseActive":true,"activationVerified":true,"configurationPending":false,"recoveryRequired":false,"targets":[{"id":"0","adapterLow":2,"adapterHigh":0,"target":3,"width":1920,"height":1080}],"tick":)" + std::to_string(tick) + "}");
    return std::pair{nativeDisplaySnapshotFresh(value, stamp, 42), nativeIdleLeaseKey(value, 10, gate)};
  };
  const auto read = [&] {
    ++run.reads;
    const auto [fresh,key] = snapshot(now);
    require(!key.empty(), "Synthetic lease was not valid");
    const bool ready = nativeLeaseReadingAccepted(fresh, false);
    report.idleLeasePending = !ready && !key.empty();
    lease.request(ready ? std::string{} : key);
    return std::string(ready ? "ready" : "pending");
  };
  const auto publish = [&](const std::string& value) {
    if (value == "ready" && run.firstReady < 0) run.firstReady = elapsed();
  };
  while (now < start + minutes(1)) {
    while (pass <= now) {
      const bool changed = lease.due([&]() -> std::optional<std::string> {
        ++run.checks;
        const auto [fresh,key] = snapshot(pass);
        if (!fresh) return {};
        return key;
      });
      require(!changed, "Test needed an independent readiness announcement");
      pass += seconds(1);
    }
    if (hostResourceSampleDue(now, sampled)) {
      sampled = now; ++run.samples;
      reading.cpuPercent = load == Load::moving ? (run.samples % 2) * 20.0 :
                           load == Load::cpuStep && elapsed() >= 8000 ? 15.0 : 10.0;
      reading.memoryUsed = load == Load::memoryStep && elapsed() >= 8000 ? 55 : 50;
    }
    const bool early = now - beat >= ResourceReportPolicy::kMinInterval && resources.EarlyDue(reading, now);
    if (early || hostHeartbeatDue(now, beat)) {
      if (early && run.firstEarly < 0) run.firstEarly = elapsed();
      publish(hostHeartbeatCapabilities(report, now, read));
      resources.Sent(reading, now); beat = now; run.beats.push_back(elapsed());
    } else if (const auto changed = hostRefreshIdleReport(report, now, read)) {
      ++run.updates;
      publish(*changed);
    }
    const auto wait = hostSenderIdleWait(now, sampled, hostSenderWakeAnchor(beat, report));
    require(wait > milliseconds::zero(), "Sender would spin waiting for capability refresh");
    now += wait + milliseconds(15);
  }
  return run;
}
void idlePublicationDeadline() {
  const auto flat = idlePublication(Load::flat, 3);
  const auto cpu = idlePublication(Load::cpuStep, 3);
  const auto memory = idlePublication(Load::memoryStep, 3);
  const auto ready = idlePublication(Load::cpuStep, 0);
  const auto missing = idlePublication(Load::cpuStep, 90);
  const auto moving = idlePublication(Load::moving, 3);
  std::cout << "First ready report ms: flat " << flat.firstReady << ", CPU " << cpu.firstReady
            << ", memory " << memory.firstReady << ", moving " << moving.firstReady
            << ", early CPU heartbeat " << cpu.firstEarly << ", never ready " << missing.firstReady << '\n';
  for (const auto* run : {&flat,&cpu,&memory,&ready,&missing,&moving}) {
    require(run->samples == 30, "Resource sample cadence changed");
    require(run->reads <= 7, "Capability reads exceeded the regular refresh budget");
    for (size_t i = 1; i < run->beats.size(); ++i) {
      const auto gap = run->beats[i] - run->beats[i-1];
      require(gap >= 3000 && gap <= 10050, "Resource heartbeat interval changed");
    }
  }
  require(ready.firstReady == 0 && !ready.checks && !ready.updates, "A healthy display was rechecked");
  require(missing.firstReady == -1 && missing.checks == 2 && !missing.updates, "Repeated retry or false readiness on old data");
  require(flat.firstReady >= 9750 && flat.firstReady <= 10050 && flat.updates == 0, "No-load control did not refresh with the heartbeat");
  require(cpu.firstEarly >= 8000 && cpu.firstEarly < 8200 && cpu.beats == memory.beats && cpu.beats.size() == ready.beats.size()
          && cpu.beats.size() == missing.beats.size(), "Readiness changed the resource heartbeat schedule");
  for (const auto* run : {&cpu,&memory,&moving}) {
    require(run->checks == 2, "The retry budget was not exhausted");
    require(run->firstReady >= 9750 && run->firstReady <= 10050, "An early resource heartbeat deferred idle readiness past one report interval");
    require(run->updates == 1, "Expected a single changed report between resource heartbeats");
  }
}

void idleLeaseRecheck() {
  NativeLeaseRecheck check;
  using Reading=std::optional<std::string>;
  constexpr auto lease="10:device:42:8/0:1:2:3:1920:1080";
  unsigned reads=0;
  const auto refresh=[&]() -> Reading {++reads;return lease;};
  const auto stale=[&]() -> Reading {++reads;return {};};
  require(!check.due(refresh)&&reads==0,"Read a display without a pending report");
  for(int i=0;i<30;++i)check.request(lease);
  require(check.due(refresh)&&!check.due(refresh)&&reads==1,"Fresh publication was missed or repeatedly announced");
  check.request(lease);
  require(!check.due(stale)&&check.due(refresh)&&reads==3,"The pending report raced the end of a pass");
  check.request(lease);
  for(int i=0;i<20;++i){
    check.request(lease);
    require(!check.due(stale),"Old publication announced");
  }
  require(!check.due(refresh)&&reads==5,"A permanently stale display caused an unbounded recheck");
  check.request({});
  check.request(lease);
  require(!check.due([&]() -> Reading {check.request({});check.request(lease);return lease;}),
          "A read completed an identical request made after cancellation");
  require(check.due(refresh),"Lost the request made after cancellation");
  for(const auto* key:{"","10:device:42:9/0:1:2:3:1920:1080","11:device:42:8/0:1:2:3:1920:1080","10:device:42:8/0:1:2:8:1920:1080"}){
    check.request(lease);
    require(!check.due([&]() -> Reading {return key;})&&!check.due(refresh),"Another lease or invalid publication completed a pending report");
  }
  check.request(lease);
  require(!check.due([&]() -> Reading {check.request("other");return lease;}),"Superseded request announced");
  require(check.due([]() -> Reading {return "other";}),"Lost a request arriving during the read");
  check.request(lease);
  check.request({});
  require(!check.due(refresh),"A regular fresh report left a pending announcement");
}

// The loop's clock goes with the wall while Windows is awake, and is behind the uptime by what it slept (never ahead of it).
void loopClock() {
  const uint64_t awake = awakeMillis(), up = GetTickCount64(); Sleep(200); const uint64_t later = awakeMillis();
  require(awake > 0 && awake <= up + 50, "The awake time is ahead of the uptime");
  require(later - awake >= 150 && later - awake < 5000, "The awake time does not go with the clock");
}
// The capability report: a fresh tick as ever; an old one only under a stream whose video is being relayed.
void reading() {
  require(nativeLeaseReadingAccepted(true, false) && nativeLeaseReadingAccepted(true, true), "A fresh publication was refused");
  require(nativeLeaseReadingAccepted(false, true), "An old tick under a relayed stream made its display pending");
  require(!nativeLeaseReadingAccepted(false, false), "An old tick with no stream was accepted");
}
}
int main() {
  try {
    gate(); relay(); pass(); loopClock(); reading(); idleLeaseRecheck(); idlePublicationDeadline();
    std::cout << "{\"kind\":\"host-held-record\",\"checks\":" << checks << "}\n";
    return 0;
  } catch (const std::exception& error) { std::cerr << "held record check failed: " << error.what() << "\n"; return 1; }
}
