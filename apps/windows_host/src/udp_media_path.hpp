#pragma once
// udp-media-v1, the Host's path (docs/remote-session-protocol.md, "UDP
// media"). udp_media.hpp decides what goes on the wire; this decides whether media
// goes there at all. No socket, thread or clock of its own: udp_probe_leg.hpp runs it.
// Any doubt leaves media on WebSocket, and nothing here can end a session. Custom
// crypto framing: it needs independent review before it carries real media.
//
// Three threads. The broker channel's receive thread exchanges keys, the worker pipe
// reader routes media, and the leg's thread owns everything below "Leg thread". They
// share only what `mutex_` guards, held for a few assignments, so the pipe reader
// never waits for pacing or sealing.
#include "udp_probe.hpp"
#include "udp_path_pause.hpp"
#include "udp_return_late.hpp"
#include "../../../native/windows_video/udp_media_crypto.hpp"
#include "../../../native/windows_video/udp_direct.hpp"
#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <string_view>

namespace host {
namespace udpcore=multitap::udp;
// tiles-hold-v1: how long the encoder adds no tiles when asked to (decide, below).
inline constexpr uint64_t tileHoldUs=1500000;
// hostAction 271, each path change: `stage` the path now, `error` why (fixed codes).
inline constexpr uint32_t udpPathAction=271,udpPathOnUdp=1,udpPathOnWss=2,udpPathHeld=3;  // 3: stayed on UDP through a dark network
// 4: this PC's socket refused datagrams. `error` is how many since the last such row (at most one every 10 s), `cause` the socket error.
inline constexpr uint32_t udpPathRefused=4;
enum UdpPathReason:uint32_t{udpPathProven=1,udpPathNewStream=2,udpPathSilent=3,udpPathTooLarge=4,udpPathStalled=5,udpPathExhausted=6,udpPathSealFailed=7,udpPathSocketFailed=8,
  // With stage 3: the client's network was away and is heard again on UDP (udp_path_pause.hpp). `cause` is how long
  // no report came, in milliseconds. Written for pauses of udpPauseRecordUs and more: the ones a verdict was near.
  udpPathPaused=9,
  // With stage 3, host-held-v1 (held_record.hpp): this leg's own thread, whose pump runs every few milliseconds while
  // media is on UDP, did not pump for udpLegLateUs or more. `cause`: that gap in ms in its low 16 bits (65535 at
  // most), and above them how much of it the thread did not spend waiting for its timer, its socket or a wake, in
  // ms (all of the gap: the leg was held inside its own work, on a lock, a hook or a journal row; none of it: its
  // thread asked for a few milliseconds and was not woken). One row every 10 s at most.
  udpPathLegLate=10,
  // return-late-v1 (udp_return_late.hpp): what the Host sent on UDP arrived, only the client's reports came late. With
  // stage 3: media stayed on UDP through a silence that would have sent it to WebSocket before, `cause` its length in
  // milliseconds. With stage 1: media left for such a silence and came back at once, `cause` the milliseconds it was away.
  udpPathReturnLate=11};
inline constexpr uint64_t udpPauseRecordUs=700000,udpLegLateUs=500000,udpReadLateUs=3000;
// UDP that carried the stream this long works: what was before no longer makes the wait after the next failure longer (apply, below).
inline constexpr uint64_t udpForgetUs=600000000;
// With nothing to send and nothing due, the leg's thread sleeps this long at most, where it otherwise runs every millisecond (rest,
// below); what arrives or is handed over wakes it at once. Not longer: that a busy PC read a report late shows in how late this thread
// is (unreadUs), and what a sleep hides of it has to stay, with udpReadLateUs, under what the rate controller takes for a queue
// (BitrateController::probeExcessUs, 10 ms).
inline constexpr uint64_t udpRestUs=5000;
inline uint32_t udpLegLateCause(uint64_t gapUs,uint64_t workedUs){
  const auto ms=[](uint64_t us){return uint32_t(std::min<uint64_t>(us/1000,65535));};
  return ms(gapUs)|ms(workedUs)<<16;
}
// What the path may ask of its session. They only store (AgentBridge::keyFrame) or
// take a short lock, and none is called once `detach` returns: the leg's thread can
// outlive the Agent.
struct UdpMediaHooks {
  std::function<void()> keyFrame;
  // FEEDBACK while on UDP: round trip (0 none), datagrams received and lost since the
  // last one, then the wire bytes of what was received (the count at the mean size of what
  // was sent) and of what was sent since the last one, then how long (us) the report may have
  // waited here before this thread read it. Returns the pacing target.
  std::function<int(uint64_t,uint32_t,uint32_t,uint32_t,uint32_t,uint32_t)> feedback;
  std::function<void()> backlog;
  std::function<int(bool)> path;  // media is now on UDP or not; the pacing target
  // A LOSS: every frame after this PTS is lost to the client's decoder. The next frame
  // must reference only that one or older, or be an IDR; either way it is marked.
  std::function<void(uint64_t)> recover;
  std::function<void(const std::string&,uint16_t)> local;
  std::function<void(const std::string&,uint16_t)> reflexive;
  std::function<void(uint32_t,uint16_t,const std::string&)> input;
  // tiles-keep-v1, right before `recover` for the same LOSS: the client's compositor took no tile packet
  // from this sequence on (lossless_tile_source.hpp, lost).
  std::function<void(uint32_t)> tilesLost;
  // office-rate-v1, after each feedback and path change: the most a burst may leave at, 0 for the pacer's own rate.
  std::function<int()> pace;
  // tiles-hold-v1: media waits to go on UDP until the tile packets on WebSocket are through (decide): the encoder sends
  // no new ones for tileHoldUs (lossless_tile_source.hpp, hold). Asked again while the wait lasts.
  std::function<void()> holdTiles;
};
class UdpMediaPath {
 public:
  using Record=std::function<void(uint32_t,uint32_t,uint32_t)>;  // stage, reason, silence cause (0 for other reasons)
  UdpMediaPath(const UdpLegId& id,UdpMediaHooks hooks,Record record,bool direct=false):id_(id),hooks_(std::move(hooks)),record_(std::move(record)),directEnabled_(direct){}
  void peer(std::vector<udpcore::DirectEndpoint> candidates){if(directEnabled_){std::lock_guard lock(mutex_);candidates_=std::move(candidates);}}
  void local(const std::string& address,uint16_t port){if(directEnabled_){std::lock_guard lock(hookMutex_);if(hooks_.local)hooks_.local(address,port);}}
  void reflexive(const std::string& address,uint16_t port){if(directEnabled_){std::lock_guard lock(hookMutex_);if(hooks_.reflexive)hooks_.reflexive(address,port);}}
  template<class Send> bool directReceived(std::span<const uint8_t> bytes,udpcore::DirectEndpoint from,uint64_t now,Send&& send){return directEnabled_&&direct_.received(bytes.data(),bytes.size(),from,now,std::forward<Send>(send));}
  bool directAccepts(udpcore::DirectEndpoint from,uint64_t now)const{return directEnabled_&&direct_.accepts(from,now);}
  template<class Send> void directTick(uint64_t now,Send&& send){if(directEnabled_)direct_.tick(now,std::forward<Send>(send));}
  std::optional<udpcore::DirectEndpoint> directTarget(uint64_t now)const{
    // Direct media still depends on current broker control/authorization. A
    // dark control path returns to the revocable relay, even if P2P is alive.
    const auto heard=wssHeard_.load();return directEnabled_&&heard&&now>=heard&&now-heard<2000000?direct_.target(now):std::nullopt;
  }
  void directRelay(udpcore::DirectEndpoint endpoint){if(directEnabled_)direct_.relay(endpoint);}
  // Any thread: this leg is done. Media on UDP comes back at a forced IDR first, because
  // a replaced leg's session goes on and its client would wait for one. No record: the
  // caller may be the receive thread, and a journal write can wait.
  void detach()noexcept{
    bool was=false;{std::lock_guard lock(mutex_);was=route_==Route::udp;route_=Route::wss;ended_=true;}
    std::lock_guard lock(hookMutex_);
    if(was&&hooks_.path)hooks_.path(false);
    if(was&&hooks_.keyFrame)hooks_.keyFrame();
    hooks_={};
  }
  // A PING was answered, so this leg's relay forwards this client. Without a precise
  // timer the pacer could not hold the target, so the leg never says so.
  void probePassed()noexcept{probePassed_=true;}

  // Receive thread: the reply to send, once per grant. A failure uses up the grant
  // and the session stays on WebSocket. The Broker's substitute would pass here: not
  // end-to-end.
  std::optional<std::string> exchange(const Json& message,const std::string& session,int target){
    udpcore::PublicKey client;
    if(!probePassed_||target<=0||message.get("protocol").string()!=udpMediaProtocol||!udpBase64(message.get("publicKey").string(),client))return {};
    if(exchanged_.exchange(true))return {};
    udpcore::X25519 pair;udpcore::Secret<udpcore::keyBytes> shared;auto keys=std::make_unique<udpcore::SessionKeys>();
    if(!pair.valid()||!pair.agree(client,shared)||!udpcore::deriveKeys(shared,client,pair.publicKey(),reinterpret_cast<const uint8_t*>(session.data()),session.size(),udpcore::Role::host,*keys))return {};
    const auto reply=udpMediaKeyMessage(pair.publicKey(),session);if(reply.empty())return {};
    std::lock_guard lock(mutex_);keys_=std::move(keys);target_=target;return reply;
  }

  // Pipe reader. True: this message left WebSocket for good, with exactly its bytes.
  // `recovery`: video that answers a LOSS (the worker's mark, already taken off the bytes).
  bool outgoing(bool text,std::vector<uint8_t>& bytes,bool recovery=false){
    // tiles-keep-v1: a tile packet that stays on WebSocket arrives. The newest such one is what a client
    // has when a LOSS comes before any tile packet left on UDP.
    const uint32_t tiles=text?0:udpcore::tileSequence(bytes.data(),bytes.size());
    const bool taken=route(text,bytes,recovery);
    if(tiles&&!taken)wssTiles_=tiles;
    return taken;
  }
  // Pipe reader: a change of the path waits for the leg's thread, which may be resting.
  bool changed(){std::lock_guard lock(mutex_);return !changes_.empty();}
 private:
  bool route(bool text,std::vector<uint8_t>& bytes,bool recovery){
    if(text){observe(bytes);return false;}
    const uint8_t kind=!bytes.empty()&&bytes[0]==2?udpcore::classAudio:udpcore::classVideo;udpcore::Envelope envelope;
    if(!udpcore::parseEnvelope(bytes.data(),bytes.size(),kind,envelope))return false;
    const bool video=kind==udpcore::classVideo;const size_t size=bytes.size();
    std::lock_guard lock(mutex_);
    if(video)epoch_=envelope.epoch;
    // The first IDR after stream.info opens the relay's gate and must follow that
    // text in order, so it stays on WebSocket whatever the path.
    if(envelope.key&&!firstKey_){firstKey_=true;return false;}
    if(route_==Route::armed&&envelope.key){
      if(!udpcore::fragmentCount(size)){route_=Route::wss;changes_.push_back({false,udpPathTooLarge,false});return false;}
      route_=Route::udp;changes_.push_back({true,udpPathProven,false});
    }
    // sound-over-size-v1 (stream_sound.hpp): while the picture changes its size the sound goes on in the epoch the client
    // still has, and only UDP takes it there (the relay lets nothing of a stream pass that is being changed). Changes that
    // follow each other find the picture on WebSocket still: where this leg works and only waits for its key frame, the sound needs none.
    if(route_!=Route::udp&&(video||!resizing_||!soundReady_||ended_))return false;
    // A key frame too large for UDP makes WebSocket active by itself; a P-frame needs one.
    if(video&&!udpcore::fragmentCount(size)){route_=Route::wss;changes_.push_back({false,udpPathTooLarge,!envelope.key});return false;}
    if(!video&&udpcore::fragmentCount(size)>udpcore::maxAudioFragments)return false;
    if(inboxBytes_+size>udpcore::maxKeptBytes){
      // The leg stopped draining, so it would not act on a change: ask from here.
      route_=Route::wss;inbox_.clear();inboxBytes_=0;changes_.push_back({false,udpPathStalled,false});askKeyFrame();return false;
    }
    inboxBytes_+=size;inbox_.push_back({std::move(bytes),envelope.key,video,video&&recovery,!video&&audioOpus_});return true;
  }
 public:

  // Channel's receive thread: the client's stream.feedback arrived on WSS (udpProbeNowUs clock).
  void wssHeard(uint64_t nowUs)noexcept{wssHeard_=nowUs;}
  // The client's ping on the broker channel, every second whatever arrives (udp_path_pause.hpp).
  void pingHeard(uint64_t nowUs)noexcept{pingHeard_=nowUs;}
  void pauseInputs(){std::lock_guard lock(mutex_);inputMinimumEpoch_=uint32_t(epoch_)+1;}
  // audio-stats-v1, any thread: audio messages the sender took and refused since the last call.
  std::pair<uint64_t,uint64_t> takeAudio()noexcept{return {audioSent_.exchange(0),audioDropped_.exchange(0)};}
  // Leg thread: the socket refused a datagram (udp_probe_leg.hpp, udpSendBufferBytes). It is lost on this PC, before
  // any network, with its sequence used: the client sees a run of loss and its NACK brings it back like any other.
  void refused(uint32_t error)noexcept{++sendRefused_;sendError_=error;}

  // Leg thread: a datagram from the bound relay. Every client datagram is hostile until
  // its tag verifies: nothing below `open` runs for anything else.
  void received(std::span<const uint8_t> datagram,uint64_t nowUs,bool direct=false){
    if(!opener_)return;
    std::array<uint8_t,udpcore::maxPlaintext> plain;
    const size_t size=opener_->open(datagram.data(),datagram.size(),plain.data());if(!size)return;
    if(plain[0]==udpcore::kindDirectInput){
      const auto heard=wssHeard_.load();
      if(!direct||!onUdp_||!heard||nowUs<heard||nowUs-heard>=2000000||size<udpcore::directInputHeader)return;
      const uint32_t sequence=udpcore::get32(plain.data()+1);const uint16_t epoch=udpcore::get16(plain.data()+5),length=udpcore::get16(plain.data()+7);
      if(!sequence||epoch<inputMinimumEpoch_||epoch!=this->epoch()||size!=udpcore::directInputHeader+length)return;
      std::lock_guard lock(hookMutex_);if(hooks_.input)hooks_.input(sequence,epoch,std::string(reinterpret_cast<const char*>(plain.data()+udpcore::directInputHeader),length));return;
    }
    const auto control=sender_->control(plain.data(),size,nowUs);
    // return-late-v1: every report, a stale one too. The silence media left UDP for was the reports' own: no backoff,
    // the next key frame goes on UDP again.
    if(plain[0]==udpcore::kindFeedback&&size==udpcore::feedbackBytes&&late_.report(nowUs,sender_->stats().datagrams,udpcore::get32(plain.data()+6))&&!onUdp_&&late_.mayReturn(nowUs)){backoff_.forgive();returning_=true;}
    if(control.feedback){
      feedbackAt_=nowUs;
      const uint32_t arrived=control.received-received_,lost=control.lost-lost_;received_=control.received;lost_=control.lost;
      // What was sent since the last FEEDBACK, and its mean datagram: the client counts datagrams, the rate
      // controller wants what arrived as a rate (bitrate_controller.hpp, arrival).
      const auto& sent=sender_->stats();const uint64_t wire=sent.wireBytes-wireAt_,count=sent.datagrams-datagramsAt_;wireAt_=sent.wireBytes;datagramsAt_=sent.datagrams;
      if(count)meanDatagram_=double(wire)/double(count);
      const auto bytes=[](double value){return uint32_t(std::clamp(value,0.0,double(UINT32_MAX)));};
      if(onUdp_){std::lock_guard lock(hookMutex_);if(hooks_.feedback)if(const int target=hooks_.feedback(control.rttUs,arrived,lost,bytes(double(arrived)*meanDatagram_),bytes(double(wire)),unreadUs(nowUs));target>0)sender_->setTarget(target,nowUs);pace();}
    }
    // The Sender merges requests only once a key frame reaches it, so the encoder's gap
    // before that needs this limit: a client holding the keys must not turn this into
    // IDRs at packet rate. It repeats every 500 ms, so half that never starves it.
    if(control.keyFrame&&onUdp_&&control.epoch==epoch()&&nowUs-keyFrameAt_>=udpcore::keyframeIntervalUs/2){keyFrameAt_=nowUs;++clientKeys_;askKeyFrame();}
    // The same bound for LOSS, per frame time: each one costs the encoder a forced frame.
    if(control.loss&&control.lastGood&&onUdp_&&control.epoch==epoch()&&nowUs-lossAt_>=lossIntervalUs){
      lossAt_=nowUs;sender_->recovering(nowUs);
      // tiles-keep-v1: the first tile packet the client did not take. None ever left on UDP: the one after the
      // last that stayed on WebSocket, which covers what still waits here and the answer will drop.
      const uint32_t tiles=control.tilesFrom?control.tilesFrom:control.tilesNone?wssTiles_.load()+1:0;
      std::lock_guard lock(hookMutex_);
      if(hooks_.recover){if(tiles&&hooks_.tilesLost)hooks_.tilesLost(tiles);hooks_.recover(control.lastGood);}else if(hooks_.keyFrame)hooks_.keyFrame();
    }
  }
  // Leg thread, at the pace of paceUs while it has a sender, and whenever something woke it.
  template<class Send> void pump(uint64_t nowUs,Send&& send){
    std::deque<Item> items;std::vector<Change> changes;std::unique_ptr<udpcore::SessionKeys> keys;int target=0;
    {std::lock_guard lock(mutex_);keys=std::move(keys_);target=target_;items.swap(inbox_);inboxBytes_=0;changes.swap(changes_);for(const auto& candidate:candidates_)direct_.candidate(candidate);candidates_.clear();}
    if(keys){
      if(directEnabled_)direct_.configure(keys->send,keys->receive);
      sealer_=std::make_unique<udpcore::Sealer>(keys->send,id_);opener_=std::make_unique<udpcore::Opener>(keys->receive);
      sender_=std::make_unique<udpcore::Sender>(target,nowUs,udpcore::randomChallenge);keyed_=true;
    }
    if(!sender_)return;
    // host-held-v1: read before this pump changes the path, so a gap is measured on the path it happened on.
    if(onUdp_&&pumpedAt_&&nowUs>pumpedAt_&&nowUs-pumpedAt_>=udpLegLateUs&&(!lateAt_||nowUs-lateAt_>=refusedRecordUs)){
      const uint64_t gap=nowUs-pumpedAt_;
      lateAt_=nowUs;if(record_)record_(udpPathHeld,udpPathLegLate,udpLegLateCause(gap,gap>waitedUs_?gap-waitedUs_:0));
    }
    pumpedAt_=nowUs;waitedUs_=restUs_=0;
    for(const auto& change:changes)apply(change,nowUs);
    for(auto& item:items)feed(item,nowUs);
    decide(nowUs);
    if(over_)return;
    udpcore::Plain plain;
    while(sender_->next(nowUs,plain)){
      const size_t size=sealer_->seal(plain.bytes.data(),plain.size,datagram_.data());
      if(!size){leave(udpPathSealFailed,nowUs,true);break;}
      send(std::span<const uint8_t>(datagram_.data(),size));
    }
    datagrams_=sender_->stats().datagrams;repairs_=sender_->stats().repairs;recoveries_=sender_->stats().recoveries;refused_=sender_->stats().refused;
    if(const uint64_t count=sendRefused_.load();count!=refusedRecorded_&&(!refusedAt_||nowUs-refusedAt_>=refusedRecordUs)){
      if(record_)record_(udpPathRefused,uint32_t(std::min<uint64_t>(count-refusedRecorded_,UINT32_MAX)),sendError_);
      refusedRecorded_=count;refusedAt_=nowUs;
    }
    restUs_=rest(nowUs);
  }
  // Leg thread, before a pump: how long the thread waited (for its timer, its socket or a wake) since the pump before.
  // What is left of the time between the two pumps went into the leg's own work.
  void waited(uint64_t us){waitedUs_=us;}
  // Leg thread: its sender's timer, in microseconds; 0 with nothing to send. 200 ms
  // TAILs and what is left in the queue need no pacing precision off UDP. On UDP, what the
  // sender holds leaves a clump at a time (udp_media.hpp, wireClumpUs), and a still stream rests (udpRestUs).
  uint32_t paceUs()const{return !sender_||over_?0:!onUdp_?5000:sender_->waiting()?uint32_t(udpcore::wireClumpUs):restUs_?uint32_t(restUs_):1000;}
  // Leg thread, on its way out for any reason. A closed leg has already detached, so
  // media still on UDP here means this leg failed under a working session.
  void ended()noexcept{
    try{
      bool was=false;{std::lock_guard lock(mutex_);was=route_==Route::udp;route_=Route::wss;ended_=true;inbox_.clear();inboxBytes_=0;}
      if(!was)return;
      {std::lock_guard lock(hookMutex_);if(hooks_.path)hooks_.path(false);}
      askKeyFrame();++fallbacks_;if(record_)record_(udpPathOnWss,udpPathSocketFailed,0);
    }catch(...){ }
  }
 private:
  friend struct UdpMediaPathTest;
  enum class Route:uint8_t{wss,armed,udp};
  struct Item {std::vector<uint8_t> bytes;bool key=false,video=false,recovery=false,again=false;};  // again: sound the Sender may send again
  static constexpr uint64_t lossIntervalUs=30000;
  struct Change {bool onUdp=false;uint32_t reason=0;bool needsKey=false;uint32_t cause=0;};
  static std::string udpMediaKeyMessage(const udpcore::PublicKey& key,const std::string& session){
    char text[64]{};DWORD length=DWORD(sizeof(text));
    if(!CryptBinaryToStringA(key.data(),DWORD(key.size()),CRYPT_STRING_BASE64|CRYPT_STRING_NOCRLF,text,&length))return {};
    return std::string("{\"type\":\"udp.key\",\"protocol\":\"")+udpMediaProtocol+"\",\"publicKey\":\""+std::string(text,length)+"\",\"sessionId\":"+jsonQuote(session)+'}';
  }
  // stream.info opens a new picture: its first IDR is the WebSocket's (see outgoing).
  // Keys done, stream.stats carries the counters; before that not a byte changes.
  void observe(std::vector<uint8_t>& text){
    const std::string_view view(reinterpret_cast<const char*>(text.data()),text.size());
    if(view.starts_with(R"({"type":"stream.info")")){
      // What stream.info says is sent (streamAudioInfoJson): Opus packets carry a number that
      // every client plays once, so they may be sent again; PCM may not.
      const bool opus=view.find(R"("format":"opus")")!=std::string_view::npos;
      std::lock_guard lock(mutex_);firstKey_=firstKeyAsked_=false;audioOpus_=opus;resizing_=false;
      if(route_==Route::udp)changes_.push_back({false,udpPathNewStream,false});
      route_=Route::wss;
    }else if(view.starts_with(R"({"type":"stream.resize.accepted")")){std::lock_guard lock(mutex_);resizing_=true;
    }else if(view.starts_with(R"({"type":"stream.resize.failed")")){std::lock_guard lock(mutex_);resizing_=false;
    }else if(keyed_&&view.starts_with(R"({"type":"stream.stats")")&&view.back()=='}'){
      bool onUdp=false;{std::lock_guard lock(mutex_);onUdp=route_==Route::udp;}
      const auto extra=",\"udpPath\":"+std::to_string(onUdp?1:0)+",\"udpDatagrams\":"+std::to_string(datagrams_.load())+",\"udpRetransmits\":"+std::to_string(repairs_.load())+",\"udpFallbacks\":"+std::to_string(fallbacks_.load())+",\"udpRecoveries\":"+std::to_string(recoveries_.load())
        // Stall forensics: IDRs the pacer's backlog asked for, client KEYFRAME requests honoured, repair datagrams refused.
        +",\"udpBacklogKeys\":"+std::to_string(backlogKeys_.load())+",\"udpClientKeys\":"+std::to_string(clientKeys_.load())+",\"udpRefused\":"+std::to_string(refused_.load())
        // Datagrams this PC's socket refused (see `refused`): not the repairs the Sender refused above.
        +",\"udpSendRefused\":"+std::to_string(sendRefused_.load());
      text.insert(text.end()-1,extra.begin(),extra.end());
    }
  }
  // Under hookMutex_.
  void pace(){if(hooks_.pace)sender_->setPace(hooks_.pace());}
  // After a pump: how long the thread may sleep when nothing wakes it, 0 at its ordinary pace. Never past what is due: the sender's
  // own, or the report whose absence begins a pause of the client's network (udp_path_pause.hpp).
  uint64_t rest(uint64_t nowUs)const{
    const uint64_t until=onUdp_?std::min(sender_->restsUntil(),sender_->heardUs()+UdpPathPause::quietUs):0;
    return until>nowUs+1000?std::min(until-nowUs,udpRestUs):0;
  }
  // What is read now may have waited in the socket since the thread last ran: it pumps every millisecond or so while
  // media is on UDP, and a PC short of processor time runs it 20 to 100 ms late. Up to udpReadLateUs is its own pace, and
  // so is the rest it was given: a report that comes meanwhile wakes it.
  uint32_t unreadUs(uint64_t nowUs)const{const uint64_t late=pumpedAt_&&nowUs>pumpedAt_?nowUs-pumpedAt_:0;return late<=udpReadLateUs+restUs_?0:uint32_t(std::min<uint64_t>(late,UINT32_MAX));}
  uint16_t epoch(){std::lock_guard lock(mutex_);return epoch_;}
  void askKeyFrame(){std::lock_guard lock(hookMutex_);if(hooks_.keyFrame)hooks_.keyFrame();}
  void apply(const Change& change,uint64_t nowUs){
    const bool back=change.onUdp&&returning_;
    onUdp_=change.onUdp;silentRetries_=0;holding_=patient_=returning_=false;pause_.reset();
    if(change.onUdp){switchedAt_=nowUs;if(!carriedSince_)carriedSince_=nowUs;sender_->begins(nowUs);}
    else if(change.reason!=udpPathNewStream){
      if(carriedSince_&&nowUs-carriedSince_>=udpForgetUs)backoff_.reset();
      carriedSince_=0;++fallbacks_;backoff_.failed(nowUs);leftAt_=nowUs;if(change.reason==udpPathSilent&&change.cause==1)late_.left(nowUs);
    }
    if(change.needsKey)askKeyFrame();
    {std::lock_guard lock(hookMutex_);if(hooks_.path)if(const int target=hooks_.path(change.onUdp);target>0)sender_->setTarget(target,nowUs);pace();}
    if(record_)record_(change.onUdp?udpPathOnUdp:udpPathOnWss,back?udpPathReturnLate:change.reason,back?uint32_t(std::min<uint64_t>((nowUs-leftAt_)/1000,UINT32_MAX)):change.cause);
  }
  void leave(uint32_t reason,uint64_t nowUs,bool forever=false,uint32_t cause=0){
    if(directEnabled_&&direct_.target(nowUs))direct_.backoff(nowUs+5000000);
    {std::lock_guard lock(mutex_);route_=Route::wss;inbox_.clear();inboxBytes_=0;}
    over_=over_||forever;apply({false,reason,true,cause},nowUs);
  }
  void feed(Item& item,uint64_t nowUs){
    const auto admission=item.video?sender_->video(std::move(item.bytes),item.key,item.recovery):sender_->audio(std::move(item.bytes),item.again);
    if(!item.video)++(admission.queued?audioSent_:audioDropped_);
    if(!admission.requestKey||nowUs-keyFrameAt_<udpcore::keyframeIntervalUs/2)return;
    keyFrameAt_=nowUs;++backlogKeys_;askKeyFrame();
    std::lock_guard lock(hookMutex_);if(hooks_.backlog)hooks_.backlog();
  }
  void decide(uint64_t nowUs){
    if(onUdp_){
      if(sender_->exhausted()||sealer_->exhausted())leave(udpPathExhausted,nowUs,true);
      else{
        // Nothing heard on UDP nor on WSS, whose stream.feedback runs every 100 ms while media arrives: the
        // client's network is away, not this path, and WSS would only add an IDR and a backoff to come back
        // (field cases: a phone, WSS RTT 2.7 s at that moment; a PC whose wireless adapter scans). No verdict
        // while that lasts, from the third missing report on, unless the client's ping says its network
        // works: then the outage is UDP's and the verdict stands (udp_path_pause.hpp).
        const bool silent=sender_->silent(nowUs);
        const auto pause=pause_.step(nowUs,sender_->heardUs(),wssHeard_.load(),pingHeard_.load(),silent,late_.patience(nowUs,UdpPathPause::aloneUs));
        patient_=patient_||pause.patient;
        // Heard again: video gets the second a switch gets for its key frame.
        if(pause.again)switchedAt_=nowUs;
        if(pause.endedUs>=udpPauseRecordUs&&record_)record_(udpPathHeld,patient_?udpPathReturnLate:udpPathPaused,uint32_t(std::min<uint64_t>(pause.endedUs/1000,UINT32_MAX)));
        if(pause.endedUs)patient_=false;
        if(pause.hold){
          // Recorded once, when it has lasted the second after which the path would have left: cause 1 as before.
          if(!holding_&&silent&&pause_.lastingUs(nowUs)>=udpcore::feedbackSilenceUs){holding_=true;if(record_)record_(udpPathHeld,udpPathSilent,1);}
          return;
        }
        holding_=false;
        // After a retry the Sender's clock is as old as the outage: the key frame gets the
        // same second to arrive that silence is allowed.
        if(!silent||nowUs-switchedAt_<udpcore::feedbackSilenceUs){if(nowUs-switchedAt_>=udpcore::feedbackSilenceUs)silentRetries_=0;return;}
        const auto brokerHeard=wssHeard_.load();
        if(directTarget(nowUs)&&direct_.relayReady(nowUs)&&brokerHeard&&nowUs-brokerHeard<udpcore::feedbackSilenceUs){
          direct_.backoff(nowUs+30000000);switchedAt_=nowUs;sender_->recovering(nowUs);askKeyFrame();return;
        }
        const uint32_t cause=sender_->silenceCause(nowUs);
        // Datagrams arrive but no picture was made whole (cause 3): the path carries less than was sent, and the
        // rate has been cut by now. Once more from a key frame at that rate, udpSilentRetries times, before the
        // stream leaves for WebSocket and its backoff (30 s and more). Closed loop (udp_rate_loop_test.cpp): a
        // link that fell to an eighth under a 144 fps game, or was gone for 1.5 s, cost 30 to 60 s away from UDP.
        if(cause==3&&silentRetries_<udpSilentRetries){++silentRetries_;switchedAt_=nowUs;sender_->recovering(nowUs);askKeyFrame();if(record_)record_(udpPathHeld,udpPathSilent,cause);}
        else leave(udpPathSilent,nowUs,false,cause);
      }
      return;
    }
    const bool fresh=feedbackAt_&&nowUs-feedbackAt_<udpcore::feedbackSilenceUs;bool ask=false,hold=false;
    if(const uint32_t tiles=wssTiles_.load();tiles!=tilesSeen_){tilesSeen_=tiles;tilesAt_=nowUs;}
    {std::lock_guard lock(mutex_);
      soundReady_=fresh&&!over_&&!ended_&&carriedSince_&&sender_->proven()&&backoff_.mayProbe(nowUs);
      if(route_==Route::armed){if(!fresh)route_=Route::wss;}
      else if(route_==Route::wss&&fresh&&!over_&&!ended_&&sender_->proven()&&backoff_.mayProbe(nowUs)){
        // The leg can start after the stream's first IDR went by unseen: that needs
        // a key frame of its own on WebSocket before one may go on UDP.
        if(firstKey_){
          // The key frame on UDP overtakes a tile packet still under way on WebSocket, and the client drops what comes
          // from the path it left: a gap in the tiles, which sends them all again. So the switch waits until no tile
          // packet has left for tileQuietUs. A new stream sends its whole picture in tiles in the first second or two,
          // and a desktop with something moving on it never stops: the encoder is asked to add none for a moment
          // (tiles-hold-v1). Tiles that go away are still told, so the wait has an end: tileQuietMostUs.
          if(!readyAt_)readyAt_=nowUs;
          if(!tilesAt_||nowUs-tilesAt_>=tileQuietUs||nowUs-readyAt_>=tileQuietMostUs){route_=Route::armed;readyAt_=heldAt_=0;ask=true;}
          else if(!heldAt_||nowUs-heldAt_>=tileHoldAgainUs){heldAt_=nowUs;hold=true;}
        }
        else if(!firstKeyAsked_){firstKeyAsked_=true;ask=true;}
      }
    }
    if(hold){std::lock_guard lock(hookMutex_);if(hooks_.holdTiles)hooks_.holdTiles();}
    if(ask)askKeyFrame();
  }

  const UdpLegId id_;
  std::mutex hookMutex_;UdpMediaHooks hooks_;
  const Record record_;
  const bool directEnabled_;udpcore::DirectPath direct_;std::vector<udpcore::DirectEndpoint> candidates_;
  std::atomic<bool> probePassed_{false},exchanged_{false},keyed_{false};
  std::atomic<uint32_t> inputMinimumEpoch_{0};
  std::atomic<uint64_t> datagrams_{0},repairs_{0},fallbacks_{0},wssHeard_{0},pingHeard_{0},recoveries_{0},audioSent_{0},audioDropped_{0},backlogKeys_{0},clientKeys_{0},refused_{0},sendRefused_{0};
  std::atomic<uint32_t> wssTiles_{0};  // tiles-keep-v1: the sequence of the newest tile packet that stayed on WebSocket
  // Guarded by mutex_.
  std::mutex mutex_;Route route_=Route::wss;bool firstKey_=false,firstKeyAsked_=false,ended_=false,audioOpus_=false;uint16_t epoch_=0;int target_=0;
  bool resizing_=false,soundReady_=false;  // between stream.resize.accepted and what ends it; UDP would take media now
  std::unique_ptr<udpcore::SessionKeys> keys_;std::deque<Item> inbox_;size_t inboxBytes_=0;std::vector<Change> changes_;
  // Leg thread. The Sender keeps running after a return to WebSocket: its TAILs are how
  // this grant's binding shows it works again, and message IDs and sequences go on.
  std::unique_ptr<udpcore::Sender> sender_;std::unique_ptr<udpcore::Sealer> sealer_;std::unique_ptr<udpcore::Opener> opener_;
  udpcore::ProbeBackoff backoff_;std::array<uint8_t,udpcore::maxDatagram> datagram_{};
  bool onUdp_=false,over_=false,holding_=false;uint64_t switchedAt_=0,feedbackAt_=0,keyFrameAt_=0,lossAt_=0;uint32_t received_=0,lost_=0;
  uint64_t carriedSince_=0;  // when media came to UDP after the last failure, 0 while it has not: a new stream's moment on WebSocket and a pause are none
  static constexpr uint64_t tileQuietUs=250000,tileQuietMostUs=4000000;uint64_t tilesAt_=0,readyAt_=0;uint32_t tilesSeen_=0;
  static constexpr uint64_t tileHoldAgainUs=1000000;uint64_t heldAt_=0;static_assert(tileHoldAgainUs<tileHoldUs);
  static constexpr int udpSilentRetries=2;int silentRetries_=0;UdpPathPause pause_;
  UdpReturnLate late_;bool patient_=false,returning_=false;uint64_t leftAt_=0;  // return-late-v1
  static constexpr uint64_t refusedRecordUs=10000000;uint64_t refusedRecorded_=0,refusedAt_=0;uint32_t sendError_=0;
  uint64_t pumpedAt_=0,waitedUs_=0,lateAt_=0;  // host-held-v1 (udpPathLegLate)
  uint64_t restUs_=0;  // the sleep the last pump allowed (rest)
  uint64_t wireAt_=0,datagramsAt_=0;double meanDatagram_=1200;  // the sender's counters at the last FEEDBACK
};
}
