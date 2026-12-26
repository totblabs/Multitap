#pragma once
// host-held-v1 (hostAction 277): where the Host itself stood still.
//
// Field, 2026-12-08: a client got no picture for 4.8 s although the session worker had made every frame on time
// (its longest gap between two frames was 26 ms), then all of them at once. In the same seconds the service's loop
// left its display publication older than its readers accept, the capability report called a display that was
// being streamed "pending", and the broker closed the session's clipboard on that word. The journal held nothing
// that said which of the service's threads had waited, or on what.
//
// Each row is one thread's own measure of a wait that was too long:
//   stage 1  the capability report read a publication whose tick was old while a stream was relayed, and kept the
//            stream's state (ServiceBridge::capabilities); `stale`: the tick's age in ms
//   stage 2  one pass of the service loop took long; `stale`: the pass in ms, `cause`: its slowest part
//            (ServiceLoopPart, service_loop_guard.hpp), `expected`: that part in ms
//   stage 3  the loop's wait came back late: its thread, the process or the whole machine did not run;
//            `stale`: how late in ms
//   stage 4  the stream's relay heard nothing from the session worker for long; `stale`: the gap in ms,
//            `expected`: how much of it the relay itself spent handing the packet before it on (all of the gap: the
//            relay waited; none of it: nothing came, or the relay's thread did not run), `cause`: what most of that
//            went to (RelayStep; 0: it spent none)
//   stage 5  the session worker left a command of this stream untaken for long (worker_commands.hpp); `stale`: how
//            long in ms, `expected`: the commands that stood behind it. The video goes on meanwhile
//   stage 6  one message of the client kept the session's lock for long (ServiceBridge::control), which the
//            service's loop waits for; `stale`: how long in ms, `cause`: 1 sign-in, 2 a resize, 3 input,
//            4 a game controller, 5 anything else
//   stage 7  the journal itself: `items` rows never reached the disk, which did not answer for long (HostLogWriter)
// `items`, of the other stages: waits of the same stage that got no row since the last one (a stage writes one row a minute at most;
// `stale` is then the longest of them and of this one, with its own `cause` and `expected`).
// The UDP leg's thread writes its own (hostAction 271 stage 3, udpPathLegLate: udp_media_path.hpp).
#include "operational_log.hpp"
#include <algorithm>
#include <chrono>
#include <optional>

namespace host {
inline constexpr uint32_t heldAction=277;
enum class HeldStage:uint32_t{leaseTick=1,loopPass=2,loopWake=3,relayGap=4,workerCommands=5,control=6};

// The loop's own clock (stages 2 and 3): GetTickCount64 goes on while Windows sleeps, and a PC that slept eleven hours was
// recorded as a Host that stood still for eleven hours, every morning. This one counts only what Windows was awake.
inline uint64_t awakeMillis(){ULONGLONG hundredNs=0;return QueryUnbiasedInterruptTime(&hundredNs)?hundredNs/10000:GetTickCount64();}

// Pure: the caller's clock. One row at most every window; what gets none is counted into the next.
class HeldGate {
 public:
  explicit HeldGate(uint64_t windowMs=60000):windowMs_(windowMs){}
  struct Row { uint32_t ms=0,detail=0,part=0,skipped=0; bool operator==(const Row&) const=default; };
  std::optional<Row> held(uint64_t ms,uint64_t nowMs,uint64_t detail=0,uint32_t part=0){
    if(ms>=longest_){longest_=ms;detail_=detail;part_=part;}
    if(written_&&nowMs-at_<windowMs_){++skipped_;return std::nullopt;}
    const Row row{clamped(longest_),clamped(detail_),part_,skipped_};
    written_=true;at_=nowMs;skipped_=0;longest_=0;detail_=0;part_=0;return row;
  }
 private:
  static uint32_t clamped(uint64_t value){return uint32_t(std::min<uint64_t>(value,UINT32_MAX));}
  uint64_t windowMs_,at_=0,longest_=0,detail_=0;uint32_t part_=0,skipped_=0;bool written_=false;
};
inline void recordHeld(HeldStage stage,const HeldGate::Row& row) noexcept {
  recordHostEvent("hostAction",{{"action",heldAction},{"stage",uint32_t(stage)},{"ok",false},{"stale",row.ms},{"expected",row.detail},{"cause",row.part},{"items",row.skipped}});
}

// Stage 4. The session worker sends something at least every second while a stream is live (a still picture's
// refresh, the statistics), so two seconds without a packet is a wait of someone's: the worker's, whose own loop
// times reach the client's stall record, or the relay's, whose time shows here.
// What the relay does with a packet. The numbers go into the records; never reuse one. The broker channel's own part
// (Agent::enqueue) has three locks that other threads take too: the rate's, the UDP leg's and the send queue's.
enum class RelayStep:uint32_t{none=0,control=1,clipboard=2,statistics=3,media=4,send=5,commands=6,sendRate=7,sendUdp=8,sendQueue=9};
class RelayGapWatch {
 public:
  static constexpr uint64_t heldMs=2000;
  struct Gap { uint64_t gapMs=0,handingMs=0; RelayStep step=RelayStep::none; bool operator==(const Gap&) const=default; };
  // A packet came from the worker. `live`: this stream's video has started.
  std::optional<Gap> arrived(uint64_t nowMs,bool live){
    std::optional<Gap> gap;
    if(live&&wasLive_&&nowMs-arrivedMs_>=heldMs)gap=Gap{nowMs-arrivedMs_,handedMs_>arrivedMs_?std::min(handedMs_,nowMs)-arrivedMs_:0,longest_};
    arrivedMs_=markedMs_=nowMs;wasLive_=live;longest_=RelayStep::none;longestMs_=0;return gap;
  }
  // The time since the last step (or since the packet came) went to this one.
  void did(RelayStep step,uint64_t nowMs){
    if(nowMs>markedMs_&&nowMs-markedMs_>longestMs_){longestMs_=nowMs-markedMs_;longest_=step;}
    markedMs_=nowMs;
  }
  // The relay is done with that packet and reads the next.
  void handed(uint64_t nowMs){handedMs_=nowMs;}
 private:
  uint64_t arrivedMs_=0,handedMs_=0,markedMs_=0,longestMs_=0;RelayStep longest_=RelayStep::none;bool wasLive_=false;
};
inline uint64_t relayMillis(){return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());}
// The relay's thread names its watch, and whatever it calls says there what it just did. On every other thread nothing is noted.
inline thread_local RelayGapWatch* relayWatch=nullptr;
struct RelayWatching {
  explicit RelayWatching(RelayGapWatch& watch){relayWatch=&watch;}
  ~RelayWatching(){relayWatch=nullptr;}
  RelayWatching(const RelayWatching&)=delete;RelayWatching& operator=(const RelayWatching&)=delete;
};
inline void relayDid(RelayStep step){if(relayWatch)relayWatch->did(step,relayMillis());}
}
