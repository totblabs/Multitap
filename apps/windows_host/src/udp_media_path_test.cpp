// The Host's UDP media path (udp_media_path.hpp) with injected time and no socket. The
// client's half is the shared core itself, joined to it in memory: a simulated link,
// not a network measurement. udp_media_loopback_test.cpp runs the real socket leg.
#include "udp_media_path.hpp"
#include "bitrate_session.hpp"
#include <iostream>
#include <map>

namespace multitap::udp {
struct TestAccess {static void nextSequence(Sealer& sealer,uint64_t next){sealer.next_=next;}};
}
namespace host {
struct UdpMediaPathTest {static void nextSequence(UdpMediaPath& path,uint64_t next){multitap::udp::TestAccess::nextSequence(*path.sealer_,next);}};
}
using namespace host;
namespace core=multitap::udp;
namespace {
int passed=0;
void require(bool value,const char* reason){if(!value)throw std::runtime_error(reason);}
using Bytes=std::vector<uint8_t>;
constexpr uint16_t streamEpoch=1;
const std::string sessionId="00000000-0000-0000-0000-000000000001";
const UdpLegId hostLeg{1,2,3,4,5,6,7,8},clientLeg{9,10,11,12,13,14,15,16};
std::string base64(std::span<const uint8_t> bytes){char text[128]{};DWORD length=DWORD(sizeof(text));require(CryptBinaryToStringA(bytes.data(),DWORD(bytes.size()),CRYPT_STRING_BASE64|CRYPT_STRING_NOCRLF,text,&length),"Base64 failed");return std::string(text,length);}
Json keyMessage(const std::string& publicKey,const std::string& protocol=udpMediaProtocol){return JsonParser::parse("{\"type\":\"udp.key\",\"protocol\":\""+protocol+"\",\"publicKey\":\""+publicKey+"\",\"sessionId\":\""+sessionId+"\"}");}
// A WSS media message: the 12-byte envelope, then a payload that says where it came from.
Bytes media(uint8_t kind,bool key,uint64_t pts,size_t payload,uint16_t epoch=streamEpoch){
  Bytes bytes(12+payload);bytes[0]=kind;bytes[1]=key?1:0;bytes[2]=uint8_t(epoch);bytes[3]=uint8_t(epoch>>8);for(int n=0;n<8;++n)bytes[4+n]=uint8_t(pts>>(8*n));
  for(size_t n=12;n<bytes.size();++n)bytes[n]=uint8_t(pts*31+n*7);return bytes;
}
Bytes video(uint64_t pts,bool key=false,size_t payload=2000){return media(1,key,pts,payload);}
Bytes textBytes(const std::string& text){return {text.begin(),text.end()};}
const Bytes streamInfo=textBytes(R"({"type":"stream.info","codec":"h264","epoch":1})");
// The client: the shared core's Receiver behind its own keys, as the design has it.
struct Client {
  core::X25519 pair;core::SessionKeys keys;std::unique_ptr<core::Sealer> sealer;std::unique_ptr<core::Opener> opener;std::optional<core::Receiver> receiver;
  std::vector<core::Receiver::Message> delivered;std::vector<Bytes> outbound;uint64_t challenge=0;size_t opened=0;
  std::string publicKey()const{return base64(pair.publicKey());}
  void adopt(const std::string& reply,uint64_t now){
    core::PublicKey host;require(udpBase64(JsonParser::parse(reply).get("publicKey").string(),host),"The reply's key is not 32 bytes of base64");
    core::Secret<core::keyBytes> shared;require(pair.agree(host,shared),"No agreement");
    require(core::deriveKeys(shared,pair.publicKey(),host,reinterpret_cast<const uint8_t*>(sessionId.data()),sessionId.size(),core::Role::client,keys),"No keys");
    sealer=std::make_unique<core::Sealer>(keys.send,clientLeg);opener=std::make_unique<core::Opener>(keys.receive);receiver.emplace(streamEpoch,now);
  }
  void take(core::Receiver::Output& output){
    for(auto& message:output.messages)delivered.push_back(std::move(message));
    for(const auto& plain:output.control)outbound.push_back(seal(plain));
  }
  Bytes seal(const Bytes& plain){Bytes out(core::maxDatagram);out.resize(sealer->seal(plain.data(),plain.size(),out.data()));require(!out.empty(),"The client could not seal");return out;}
  void datagram(std::span<const uint8_t> sealed,uint64_t now){
    if(!opener)return;
    std::array<uint8_t,core::maxPlaintext> plain;const size_t size=opener->open(sealed.data(),sealed.size(),plain.data());if(!size)return;
    ++opened;if(plain[0]==core::kindTail)challenge=core::get64(&plain[14]);
    core::Receiver::Output output;receiver->datagram(plain.data(),size,now,output);take(output);
  }
  void tick(uint64_t now){if(!receiver)return;core::Receiver::Output output;receiver->tick(now,output);take(output);}
};
struct Link {
  int keyFrames=0,backlogs=0,inputs=0,target=20000000;std::vector<bool> paths;std::vector<std::pair<uint32_t,uint32_t>> records;std::vector<uint32_t> causes;std::vector<uint64_t> recoveries;
  int tileHolds=0;std::vector<uint32_t> tilesLost,tilesAtRecover;  // tiles-keep-v1: what the hook was told, and that as each `recover` came
  struct Sample {uint64_t rtt;uint32_t received,lost;};std::vector<Sample> samples;std::vector<uint32_t> lates;int pace=0,paceAsked=0;std::vector<std::pair<uint32_t,uint32_t>> arrived;  // per FEEDBACK: bytes arrived, bytes sent
  UdpMediaPath path;Client client;uint64_t now=10000000,upDelayUs=0;size_t wire=0;bool upCut=false,downCut=false,wssFeedback=false,socketFull=false,tailsPass=false;std::function<bool(size_t)> dropDown;std::deque<std::pair<uint64_t,Bytes>> flying;
  // The leg's own loop (udp_probe_leg.hpp) in place of a pump each millisecond, with `asLeg`: one when its timer is over, after what the
  // client sent, and when media or a change of the path woke it. `rests` false: a still stream at a millisecond too, as before udpRestUs.
  // seen: each datagram, record, key frame request and report of the path, and when.
  bool asLeg=false,rests=true,woken=false;int pumps=0;uint64_t pumpAt=0;std::vector<std::array<uint64_t,4>> seen;
  UdpMediaHooks hooks(){UdpMediaHooks out{[this]{++keyFrames;seen.push_back({now,3,0,0});},[this](uint64_t rtt,uint32_t received,uint32_t lost,uint32_t arrivedBytes,uint32_t sentBytes,uint32_t lateUs){samples.push_back({rtt,received,lost});lates.push_back(lateUs);seen.push_back({now,4,received,lateUs});arrived.push_back({arrivedBytes,sentBytes});return target;},[this]{++backlogs;},[this](bool onUdp){paths.push_back(onUdp);return target;},[this](uint64_t lastGood){tilesAtRecover=tilesLost;recoveries.push_back(lastGood);}};out.tilesLost=[this](uint32_t from){tilesLost.push_back(from);};out.input=[this](uint32_t,uint16_t,const std::string&){++inputs;};out.pace=[this]{++paceAsked;return pace;};out.holdTiles=[this]{++tileHolds;};return out;}
  explicit Link(bool direct=false):path(hostLeg,hooks(),[this](uint32_t stage,uint32_t reason,uint32_t cause){records.push_back({stage,reason});causes.push_back(cause);seen.push_back({now,2,stage*256+reason,cause});},direct){}
  // The client on the broker channel, as the app does it (`wssFeedback`): stream.feedback for each 100 ms in
  // which a media message arrived, and a ping each second whatever arrives, heard `pingLagUs` later. One that
  // falls due while that channel carries nothing (`brokerCut`, `away`) is written when it carries again.
  bool brokerCut=false,pingDue=false;uint64_t pingLagUs=0;size_t reported=0;std::vector<uint64_t> pings;
  void step(int milliseconds=1){
    for(int n=0;n<milliseconds;++n){
      now+=1000;
      if(wssFeedback){
        const bool up=!away&&!brokerCut;
        if(up&&now%100000==0){if(client.delivered.size()!=reported)path.wssHeard(now);reported=client.delivered.size();}
        if(now%1000000==0)pingDue=true;
        if(pingDue&&up){pings.push_back(now+pingLagUs);pingDue=false;}
      }
      for(auto ping=pings.begin();ping!=pings.end();)if(*ping<=now){path.pingHeard(now);ping=pings.erase(ping);}else ++ping;
      if(!asLeg||woken||path.changed()||now>=pumpAt){
        woken=false;++pumps;
        path.pump(now,[&](std::span<const uint8_t> bytes){seen.push_back({now,1,bytes.size(),0});if(socketFull){path.refused(10035);return;}++wire;if(away){if(!downCut)heldDown.emplace_back(bytes.begin(),bytes.end());return;}if(!downCut&&!(dropDown&&dropDown(wire)&&!(tailsPass&&bytes.size()<100)))client.datagram(bytes,now);});
        uint32_t wait=path.paceUs();if(!wait||(!rests&&wait>1000&&!paths.empty()&&paths.back()))wait=1000;pumpAt=now+wait;
      }
      client.tick(now);
      for(auto& bytes:client.outbound)if(away||upHeld)heldUp.push_back(std::move(bytes));else if(!upCut)flying.push_back({now+upDelayUs,std::move(bytes)});
      client.outbound.clear();
      while(!flying.empty()&&flying.front().first<=now){path.received(flying.front().second,now);flying.pop_front();woken=true;}
    }
  }
  // The client's network away (`away`): what either side sends is held, the Host's only without downCut, and
  // arrives in order when it is back.
  // upHeld: only what the client sends is held (return-late-v1).
  bool away=false,upHeld=false;std::vector<Bytes> heldDown,heldUp;
  void back(){away=upHeld=false;for(const auto& bytes:heldDown)client.datagram(bytes,now);heldDown.clear();for(const auto& bytes:heldUp)path.received(bytes,now);heldUp.clear();woken=true;}
  void handshake(){
    path.probePassed();const auto reply=path.exchange(keyMessage(client.publicKey()),sessionId,target);
    require(bool(reply),"The key exchange failed");client.adopt(*reply,now);
  }
  bool stepUntil(const std::function<bool()>& done,int milliseconds){for(int n=0;n<milliseconds&&!done();++n)step();return done();}
  void armed(){const int before=keyFrames;require(stepUntil([&]{return keyFrames>before;},2000),"Proof never armed the switch");}
  bool hasRecord(uint32_t stage,uint32_t reason)const{return std::find(records.begin(),records.end(),std::pair{stage,reason})!=records.end();}
  double stat(const char* key){auto text=textBytes(R"({"type":"stream.stats","encodedFps":60})");path.outgoing(true,text);return JsonParser::parse(std::string(text.begin(),text.end())).get(key).number(-1);}
};
bool route(Link& link,const Bytes& message){auto copy=message;const bool taken=link.path.outgoing(false,copy);if(taken)link.woken=true;else require(copy==message,"A message left on WebSocket was altered");return taken;}
// Session, first IDR on WebSocket, keys, proof, then the key frame that switches.
uint64_t onUdp(Link& link){
  require(!route(link,video(1000,true)),"The first IDR did not stay on WebSocket");
  link.handshake();link.armed();require(route(link,video(2000,true)),"The armed key frame did not go on UDP");link.step(5);require(link.hasRecord(udpPathOnUdp,udpPathProven),"No record of the switch");return 2000;
}
void play(Link& link,int milliseconds,uint64_t& pts){for(int at=0;at<milliseconds;at+=16){pts+=16667;route(link,video(pts));link.step(16);}}
Bytes feedbackPlain(uint64_t challenge,uint32_t highest=0,uint32_t received=0){Bytes plain(core::feedbackBytes);plain[0]=core::kindFeedback;core::put32(&plain[2],highest);core::put32(&plain[6],received);core::put64(&plain[26],challenge);return plain;}
Bytes keyframePlain(uint16_t epoch){Bytes plain(core::keyframeBytes);plain[0]=core::kindKeyframe;core::put16(&plain[2],epoch);return plain;}
Bytes nackPlain(uint32_t id){Bytes plain(2+core::nackEntryBytes);plain[0]=core::kindNack;plain[1]=1;core::put32(&plain[2],id);core::put16(&plain[6],0);core::put16(&plain[8],1);return plain;}
// The right shape and any sequence, but no key: what anyone on the path could send.
Bytes forged(const Bytes& plain,uint64_t sequence){Bytes out(core::headerBytes+plain.size()+core::tagBytes);out[0]=3;std::copy(clientLeg.begin(),clientLeg.end(),out.begin()+1);core::put64(&out[9],sequence);std::copy(plain.begin(),plain.end(),out.begin()+core::headerBytes);return out;}

void exchangeRules(){
  {Link link;require(!link.path.exchange(keyMessage(link.client.publicKey()),sessionId,link.target),"A key before any PING was answered was accepted");
    require(!link.path.exchange(keyMessage(link.client.publicKey()),sessionId,link.target),"A refused key used up the grant");}
  {Link link;link.path.probePassed();const auto key=link.client.publicKey();
    require(!link.path.exchange(keyMessage(key),sessionId,0),"A key with no bitrate controller was accepted");
    require(!link.path.exchange(keyMessage(key,"udp-media-v2"),sessionId,link.target),"Another protocol's key was accepted");
    require(!link.path.exchange(keyMessage(key.substr(0,43)),sessionId,link.target),"A key without its padding was accepted");
    require(!link.path.exchange(keyMessage(std::string(44,'-')),sessionId,link.target),"A key in the URL alphabet was accepted");
    const auto reply=link.path.exchange(keyMessage(key),sessionId,link.target);require(bool(reply),"The valid key was refused after malformed ones");
    const auto parsed=JsonParser::parse(*reply);const auto* fields=std::get_if<Json::Object>(&parsed.value);require(fields&&fields->size()==4&&parsed.get("type").string()=="udp.key"&&parsed.get("protocol").string()==udpMediaProtocol&&parsed.get("sessionId").string()==sessionId,"The reply is not exactly the contract's message");
    const auto text=parsed.get("publicKey").string();require(text.size()==44&&text.back()=='='&&text!=key,"The reply's key has the wrong shape");
    require(!link.path.exchange(keyMessage(key),sessionId,link.target),"A second key was accepted for one grant");
    link.client.adopt(*reply,link.now);require(link.stepUntil([&]{return link.client.opened>0;},300),"The two sides did not derive the same keys");
    require(!route(link,video(1,true))&&link.keyFrames==0,"Keys alone moved something");}
  // The small-order point gives an all-zero secret, which aborts and spends the grant.
  {Link link;link.path.probePassed();const std::array<uint8_t,32> zero{};require(!link.path.exchange(keyMessage(base64(zero)),sessionId,link.target),"An all-zero shared secret was accepted");
    require(!link.path.exchange(keyMessage(link.client.publicKey()),sessionId,link.target),"A grant was reused after a failed exchange");
    link.step(500);require(link.wire==0&&link.path.paceUs()==0,"A failed exchange started a sender");}
  ++passed;
}
void proofRequired(){
  Link link;require(!route(link,video(1,true)),"The first IDR did not stay on WebSocket");link.handshake();link.upCut=true;
  const auto tails=[&]{const size_t before=link.wire;link.step(1000);return link.wire-before;};
  // No FEEDBACK: TAILs on the 200 ms timer and nothing else, for as long as it takes.
  for(int second=0;second<3;++second){const auto count=tails();require(count>=4&&count<=6,"Not a TAIL every 200 ms before the proof");require(link.keyFrames==0,"The switch armed with no proof of the address");require(!route(link,video(uint64_t(second)+2,true)),"Media left WebSocket with no proof");}
  // Holding the keys proves nothing: only an echo of a challenge sent to that address does.
  link.upCut=false;link.client.outbound.clear();
  link.path.received(link.client.seal(feedbackPlain(0x1234567890abcdefULL)),link.now);link.path.received(link.client.seal(feedbackPlain(0)),link.now);link.client.receiver.reset();link.step(50);
  require(link.keyFrames==0,"FEEDBACK with a made-up challenge counted as proof");
  link.path.received(link.client.seal(feedbackPlain(link.client.challenge)),link.now);link.client.opener.reset();link.step(5);require(link.keyFrames==1,"A real echo did not arm the switch");++passed;
}
void switching(){
  Link link;require(!route(link,video(1000,true)),"The first IDR did not stay on WebSocket");link.handshake();link.armed();
  require(!route(link,video(1100)),"A P-frame left WebSocket before the key frame");require(!route(link,media(2,false,1110,1920)),"Audio left WebSocket before the key frame");require(link.paths.empty(),"The path moved before the key frame");
  const auto key=video(2000,true,90000),next=video(2100),sound=media(2,false,2110,1920);
  require(route(link,key),"The armed key frame stayed on WebSocket");require(route(link,next),"The next P-frame went back to WebSocket");require(route(link,sound),"Audio did not move with video");
  const auto cursor=media(3,false,2120,40);require(!route(link,cursor),"A cursor record left WebSocket");
  require(!route(link,textBytes(R"({"type":"pong"})")),"Text left WebSocket");
  require(link.stepUntil([&]{return link.client.delivered.size()>=3;},500),"Media did not arrive");
  require(link.paths==std::vector<bool>{true}&&link.records.size()==1&&link.records[0]==std::pair{udpPathOnUdp,uint32_t(udpPathProven)},"The switch was not recorded once");
  const auto bytesOf=[&](uint64_t pts){for(const auto& message:link.client.delivered)if(message.pts==pts)return message.bytes;return Bytes{};};
  require(bytesOf(2000)==key&&bytesOf(2100)==next&&bytesOf(2110)==sound,"Delivered bytes differ from the WSS message");require(bytesOf(1000).empty()&&bytesOf(1100).empty(),"A WebSocket message reached the UDP receiver");
  require(link.stat("udpPath")==1&&link.path.paceUs()==1000,"Stats or pacing do not show UDP");++passed;
}
void firstIdrStaysOnWss(){
  // The leg started after the stream's first IDR: it asks for one on WebSocket, once,
  // and only then for the one that goes on UDP.
  {Link link;link.handshake();link.armed();link.step(1500);require(link.keyFrames==1,"The first-IDR request repeated");
    require(!route(link,video(1,true)),"An unseen first IDR went on UDP");link.armed();require(route(link,video(2,true)),"The next key frame stayed on WebSocket");++passed;}
  // A new picture while on UDP: its stream.info is text on WebSocket, so its IDR follows
  // it there, then the path comes back at once. This is no failure: no backoff.
  {Link link;auto pts=onUdp(link);auto info=streamInfo;require(!link.path.outgoing(true,info)&&info==streamInfo,"stream.info changed");
    require(!route(link,video(pts+1)),"A frame after stream.info took UDP");link.step(2);require(link.hasRecord(udpPathOnWss,udpPathNewStream)&&!link.paths.back(),"No record of the new stream");
    require(link.stat("udpFallbacks")==0,"A new stream counted as a failure");
    require(!route(link,video(pts+2,true)),"The new stream's first IDR went on UDP");link.armed();require(route(link,video(pts+3,true)),"The path did not come back after the new stream");link.step(2);require(link.paths.back(),"The return was not recorded");++passed;}
  // stream.info while armed: the key frame that was on its way is the first IDR.
  {Link link;require(!route(link,video(1,true)),"First IDR");link.handshake();link.armed();auto info=streamInfo;link.path.outgoing(true,info);require(!route(link,video(2,true)),"An armed switch took a new stream's first IDR");++passed;}
}
void directInputGates(){
  Link link(true);onUdp(link);link.path.wssHeard(link.now);
  const auto send=[&](uint16_t epoch,bool direct,uint64_t now){Bytes plain(core::directInputHeader+2);plain[0]=core::kindDirectInput;core::put32(plain.data()+1,1);core::put16(plain.data()+5,epoch);core::put16(plain.data()+7,2);plain[9]='{';plain[10]='}';link.path.received(link.client.seal(plain),now,direct);};
  send(1,false,link.now);require(link.inputs==0,"fast input arrived over the relay");
  send(1,true,link.now);require(link.inputs==1,"authorized direct input refused");
  send(2,true,link.now);require(link.inputs==1,"unannounced input epoch admitted");
  link.path.pauseInputs();send(1,true,link.now);require(link.inputs==1,"old coordinates crossed resize");
  // A queued old on-UDP notification cannot undo the minimum epoch gate.
  route(link,media(1,true,3000,2000,2));link.step(2);send(2,true,link.now);require(link.inputs==2,"new output never regained input");
  send(2,true,link.now+2000001);require(link.inputs==2,"direct input outlived broker feedback");++passed;
}
void staleProof(){
  Link link;require(!route(link,video(1,true)),"First IDR");link.handshake();link.armed();link.upCut=true;link.step(1100);
  require(!route(link,video(2,true)),"A key frame went on UDP on a proof over a second old");require(link.paths.empty(),"A stale switch moved the path");++passed;
}
void fallback(){
  // Both ways dead: silence for 1 s, not sooner, then WSS at a forced IDR.
  {Link link;auto pts=onUdp(link);play(link,500,pts);require(link.stepUntil([&]{return link.client.delivered.size()>=20;},300),"Video did not settle");
    link.upCut=link.downCut=true;const int before=link.keyFrames;const auto cut=link.now;
    uint64_t left=0;for(int ms=0;ms<1500&&!left;ms+=16){pts+=16667;if(!route(link,video(pts)))left=link.now;link.step(16);}
    require(left,"Silence did not end UDP");require(left-cut>=900000&&left-cut<=1300000,"The fallback was not about 1 s after the silence");
    require(link.keyFrames==before+1,"No IDR was forced");require(link.hasRecord(udpPathOnWss,udpPathSilent)&&!link.paths.back(),"The fallback was not recorded");
    require(link.causes.back()==1,"Silence with no FEEDBACK was not recorded as cause 1");
    require(link.stat("udpPath")==0&&link.stat("udpFallbacks")==1,"Stats missed the fallback");
    require(!route(link,video(pts+1,true)),"The forced IDR did not go on WebSocket");require(!route(link,media(2,false,pts+2,1920)),"Audio stayed on UDP");++passed;}
  // Host to client dead: FEEDBACK keeps coming and shows nothing arrived.
  {Link link;auto pts=onUdp(link);play(link,500,pts);link.step(100);link.downCut=true;const int before=link.keyFrames;
    uint64_t left=0;const auto cut=link.now;for(int ms=0;ms<2000&&!left;ms+=16){pts+=16667;if(!route(link,video(pts)))left=link.now;link.step(16);}
    require(left&&left-cut<=1500000&&link.keyFrames==before+1,"A one-way outage froze on UDP");
    require(link.records.back()==std::pair{udpPathOnWss,uint32_t(udpPathSilent)}&&link.causes.back()==2,"A Host-to-client outage was not recorded as cause 2");++passed;}
  // An unchanged screen is not silence: FEEDBACK runs on its timer, TAIL keeps running
  // after the switch, and there is nothing newer to report. Right after the switch, past
  // many challenges, with TAILs lost.
  {Link link;const auto pts=onUdp(link);link.step(60000);require(link.stat("udpPath")==1&&link.stat("udpFallbacks")==0&&link.keyFrames==1,"An idle screen read as a failed path");require(route(link,video(pts+1)),"Idle ended UDP");++passed;}
  {Link link;auto pts=onUdp(link);play(link,200,pts);link.step(100);const auto tails=link.wire;link.step(10000);require(link.wire-tails>=48&&link.wire-tails<=52,"TAIL stopped, or changed its pace, after the switch");
    link.dropDown=[](size_t n){return n%4==0;};link.step(30000);require(link.stat("udpPath")==1&&link.stat("udpFallbacks")==0,"Lost TAILs on an idle screen read as a failed path");++passed;}
  // That must not come from giving up on silence: real outages under a still screen count.
  {Link link;auto pts=onUdp(link);play(link,200,pts);link.step(3000);link.upCut=true;const auto cut=link.now;require(link.stepUntil([&]{return link.stat("udpPath")==0;},1300),"Silence on an idle screen was missed");require(link.now-cut>=900000&&link.hasRecord(udpPathOnWss,udpPathSilent),"The idle fallback came early, or unrecorded");++passed;}
  {Link link;auto pts=onUdp(link);play(link,200,pts);link.step(3000);link.downCut=true;require(link.stepUntil([&]{return link.stat("udpPath")==0;},6000),"A one-way outage on an idle screen was missed");
    require(link.causes.back()==2,"An idle one-way outage was not recorded as cause 2");++passed;}
  // The client's whole network goes dark: its stream.feedback and its pings on WSS stop with UDP, so WSS
  // has nothing to offer. The path holds, recorded once, and UDP carries on when it returns.
  {Link link;link.wssFeedback=true;auto pts=onUdp(link);play(link,300,pts);link.step(50);
    link.upCut=link.downCut=true;link.brokerCut=true;
    for(int ms=0;ms<4000;ms+=16){pts+=16667;require(route(link,video(pts)),"A dark network left UDP");link.step(16);}
    const auto held=std::count(link.records.begin(),link.records.end(),std::pair{udpPathHeld,uint32_t(udpPathSilent)});
    require(held==1&&link.causes.back()==1&&link.stat("udpFallbacks")==0,"The hold was not recorded once, or it fell back");
    link.upCut=link.downCut=false;link.brokerCut=false;const int asked=link.keyFrames;const size_t recovering=link.recoveries.size();
    // A LOSS now, which the encoder answers with an IDR: its last good frame is 4 s old.
    require(link.stepUntil([&]{return link.keyFrames>asked||link.recoveries.size()>recovering;},1000),"No key frame was asked for after the dark spell");
    pts+=1000;const auto before=link.client.delivered.size();const auto key=video(pts,true);require(route(link,key),"The key frame after the dark spell left UDP");play(link,2000,pts);
    require(link.client.delivered.size()>before+100&&link.client.delivered[before].bytes==key,"Video did not resume on UDP");
    require(link.stat("udpPath")==1&&link.stat("udpFallbacks")==0,"UDP did not carry on after the dark spell");++passed;}
  // The client's reports are lost on UDP while media arrives: its stream.feedback goes on, the outage is
  // UDP's alone, and the path leaves as before.
  {Link link;link.wssFeedback=true;auto pts=onUdp(link);play(link,300,pts);link.step(50);link.upCut=true;
    uint64_t left=0;const auto cut=link.now;for(int ms=0;ms<1500&&!left;ms+=16){pts+=16667;if(!route(link,video(pts)))left=link.now;link.step(16);}
    require(left&&left-cut<=1300000&&link.causes.back()==1&&link.records.size()==2,"A UDP-only outage with WSS alive did not leave at once");++passed;}
  // UDP dead both ways under a broker channel that works: nothing arrives, so the client reports on neither
  // (a pause, as far as those two tell), but it pings each second. The first ping a second after its last
  // UDP report says it is there; UDP gets half a second more, then the stream leaves. Held once meanwhile.
  {Link link;link.wssFeedback=true;auto pts=onUdp(link);play(link,300,pts);link.step(50);link.upCut=link.downCut=true;
    uint64_t left=0;const auto cut=link.now;for(int ms=0;ms<4000&&!left;ms+=16){pts+=16667;if(!route(link,video(pts)))left=link.now;link.step(16);}
    require(left&&left-cut>=1400000&&left-cut<=2600000,"UDP dead both ways under a client that pings did not leave within its ping and half a second");
    require(link.causes.back()==1&&link.records.size()==3&&link.records[1]==std::pair{udpPathHeld,uint32_t(udpPathSilent)}&&link.records.back()==std::pair{udpPathOnWss,uint32_t(udpPathSilent)},"The hold and the departure were not recorded once each");
    require(link.stat("udpFallbacks")==1&&!route(link,video(pts+1,true)),"The stream did not go to WebSocket");++passed;}
  // The same from every phase of the client's second: never sooner than a second and a half, never later than two and a half.
  for(int phase=0;phase<1000;phase+=125){Link link;link.wssFeedback=true;auto pts=onUdp(link);play(link,300,pts);link.step(phase);link.upCut=link.downCut=true;
    uint64_t left=0;const auto cut=link.now;for(int ms=0;ms<4000&&!left;ms+=16){pts+=16667;if(!route(link,video(pts)))left=link.now;link.step(16);}
    require(left&&left-cut>=1400000&&left-cut<=2600000&&link.causes.back()==1,"UDP dead both ways did not leave between 1.5 and 2.5 s");}
  ++passed;
  // UDP dead both ways for 1.2 s and back: within the time a pause gets, so the stream stays, as before.
  for(int phase=0;phase<1000;phase+=125){Link link;link.wssFeedback=true;auto pts=onUdp(link);play(link,300,pts);link.step(phase);link.upCut=link.downCut=true;
    for(int ms=0;ms<1200;ms+=16){pts+=16667;require(route(link,video(pts)),"A short UDP outage left UDP");link.step(16);}
    link.upCut=link.downCut=false;int answered=link.keyFrames+int(link.recoveries.size());
    for(int ms=0;ms<3000;ms+=16){const int now=link.keyFrames+int(link.recoveries.size());pts+=16667;require(route(link,video(pts,now>answered)),"A short UDP outage left UDP after it ended");answered=now;link.step(16);}
    require(link.stat("udpFallbacks")==0&&link.stat("udpPath")==1,"A short UDP outage cost the path");}
  ++passed;
  // Dark, then WSS comes back but UDP stays dead: the ping written meanwhile is heard at once, and the
  // stream leaves half a second after it.
  {Link link;link.wssFeedback=true;auto pts=onUdp(link);play(link,300,pts);link.step(50);link.upCut=link.downCut=true;link.brokerCut=true;
    play(link,2000,pts);require(link.stat("udpPath")==1,"Fixture: the hold");link.brokerCut=false;const auto back=link.now;
    uint64_t left=0;for(int ms=0;ms<2500&&!left;ms+=16){pts+=16667;if(!route(link,video(pts)))left=link.now;link.step(16);}
    require(left&&left-back>=450000&&left-back<=700000&&link.records.back()==std::pair{udpPathOnWss,uint32_t(udpPathSilent)},"UDP stayed dead under a live WSS and did not leave half a second after the ping");++passed;}
  // Datagrams arrive but no picture is made whole (the path carries a fraction of what is sent): a key frame
  // again, twice, each with its own second, and only then WebSocket. Each try is recorded as held, cause 3.
  // The TAILs arrive: without them for two challenges the path reads as one that carries nothing (cause 2).
  {Link link;auto pts=onUdp(link);play(link,500,pts);link.step(100);link.tailsPass=true;link.dropDown=[](size_t n){return n%8!=0;};const int before=link.keyFrames;const auto cut=link.now;
    uint64_t left=0;for(int ms=0;ms<6000&&!left;ms+=16){pts+=16667;if(!route(link,video(pts,false,12000)))left=link.now;link.step(16);}
    const auto tries=std::count(link.records.begin(),link.records.end(),std::pair{udpPathHeld,uint32_t(udpPathSilent)});
    require(left&&tries==2&&link.causes.back()==3&&link.records.back()==std::pair{udpPathOnWss,uint32_t(udpPathSilent)},"A path that carries a fraction did not get its two key frames before WebSocket");
    require(left-cut>=2700000&&left-cut<=3700000&&link.keyFrames>=before+3,"The tries did not each get a second, or asked for no key frame");++passed;}
  // The same, but the path carries the stream again during the first try: UDP stays, and the tries are whole again for the next time.
  {Link link;auto pts=onUdp(link);play(link,500,pts);link.step(100);link.dropDown=[](size_t n){return n%8!=0;};
    for(int ms=0;ms<1400;ms+=16){pts+=16667;require(route(link,video(pts,false,12000)),"The first try left UDP");link.step(16);}
    require(std::count(link.records.begin(),link.records.end(),std::pair{udpPathHeld,uint32_t(udpPathSilent)})==1,"Fixture: one try");
    link.dropDown=nullptr;pts+=1000;require(route(link,video(pts,true)),"The key frame of the try left UDP");play(link,3000,pts);
    require(link.stat("udpPath")==1&&link.stat("udpFallbacks")==0,"A path that came back during a try still left UDP");++passed;}
  // Every other reason records no cause.
  {Link link;onUdp(link);require(link.causes==std::vector<uint32_t>{0},"The switch to UDP carried a cause");++passed;}
}
// A pause of the client's network (udp_path_pause.hpp): both channels unheard, then everything again.
void pauses(){
  // The rule itself.
  {UdpPathPause pause;const uint64_t t=10000000;
    require(!pause.step(t,t-100000,t-100000,0,false).hold,"Reports a moment old read as a pause");
    require(!pause.step(t+250000,t,t,0,false).hold,"Two missing reports read as a pause");
    require(pause.step(t+300000,t,t,0,false).hold&&pause.lastingUs(t+300000)==300000,"Three missing reports on both channels were not a pause");
    // UDP unheard under a broker channel that is heard: UDP's own outage.
    UdpPathPause alone;require(!alone.step(t+900000,t,t+850000,0,true).hold,"A UDP outage under a live broker channel was held");
    // No stream.feedback ever (a client without it): nothing is a pause.
    UdpPathPause never;require(!never.step(t+900000,t,0,0,true).hold,"A client that never reports on the broker channel was held");
    // Heard again on UDP: the pause ends with its length, and the video gets its second, once per silence.
    auto step=pause.step(t+1200000,t+1200000,t,0,true);require(!step.hold&&step.again&&step.endedUs==1200000,"A UDP report did not end the pause");
    require(pause.step(t+1600000,t+1200000,t,0,true).hold,"A second pause in one silence was not held");
    step=pause.step(t+1700000,t+1700000,t,0,true);require(!step.hold&&!step.again&&step.endedUs==500000,"One silence got a second second");
    // The video moved: the next pause has its own.
    (void)pause.step(t+1800000,t+1800000,t+1800000,0,false);require(pause.step(t+2200000,t+1800000,t+1800000,0,true).hold,"Fixture: a third pause");
    require(pause.step(t+2300000,t+2300000,t+1800000,0,true).again,"A new silence did not get its second");
    // The broker channel heard again, UDP not: held for aloneUs, then UDP's own outage.
    UdpPathPause back;require(back.step(t+1000000,t,t,0,true).hold,"Fixture: a pause");
    require(back.step(t+1100000,t,t+1100000,0,true).hold&&back.step(t+1599000,t,t+1590000,0,true).hold,"UDP was not given its time to follow the broker channel");
    step=back.step(t+1600000,t,t+1590000,0,true);require(!step.hold&&!step.again&&!step.endedUs&&!back.lastingUs(t+1600000),"A UDP outage that outlived the pause stayed held");
    // The client's ping: its network works. One heard a second or more after its last UDP report ends the
    // hold aloneUs later, and the verdict is not held again while UDP stays unheard.
    UdpPathPause dead;require(dead.step(t+400000,t,t,t-200000,true).hold,"Fixture: a pause");
    require(dead.step(t+1100000,t,t,t+1050000,true).hold&&dead.step(t+1599000,t,t,t+1050000,true).hold,"UDP was not given its time to follow the ping");
    step=dead.step(t+1600000,t,t,t+1050000,true);require(!step.hold&&!step.again&&!step.endedUs&&!dead.lastingUs(t+1600000),"UDP dead under a client that pings stayed held");
    require(!dead.step(t+5000000,t,t,t+4900000,true).hold&&!dead.lastingUs(t+5000000),"The verdict on a dead UDP path was held a second time");
    step=dead.step(t+5100000,t+5100000,t,t+4900000,true);require(!step.hold&&!step.again&&!step.endedUs,"An outage the verdict was taken on ended as a pause");
    // A ping heard sooner than that was written before the silence (a slow broker channel): still a pause.
    UdpPathPause early;require(early.step(t+1000000,t,t,t+900000,true).hold&&early.step(t+1900000,t,t,t+900000,true).hold&&early.step(t+9000000,t,t,t+999999,true).hold,"A ping from before the silence ended the hold");
    // The ping that was written while away is heard first when the network is back, the UDP report after it:
    // a pause that ended, with its length and the video's second.
    UdpPathPause first;require(first.step(t+1200000,t,t,0,true).hold&&first.step(t+1210000,t,t,t+1210000,true).hold,"A ping at the end of a pause took the hold away");
    step=first.step(t+1250000,t+1250000,t,t+1210000,true);require(!step.hold&&step.again&&step.endedUs==1250000,"A pause whose ping came first was not ended by the UDP report");
    // Media arrives (stream.feedback heard) and the client pings: no pause at all, as without the ping.
    UdpPathPause oneWay;require(!oneWay.step(t+2000000,t,t+1950000,t+1900000,true).hold,"A UDP outage under a live broker channel was held for its ping");
    ++passed;}
  // The path through such a pause. Away `awayMs` from `phase` ms into a report interval; what the Host sent
  // meanwhile is held and arrives at once (an access point that keeps it) or is gone; the client's own reports
  // of that time arrive first, or are gone too; the broker channel is back `lagMs` later, with the ping the
  // client wrote meanwhile. `udpDead`: UDP carries nothing either way afterwards. `inFlightMs`: a ping written
  // just before is heard that far into the pause. The encoder answers each request with a key frame.
  struct Seen {bool left=false;int askedAway=0,askedAfter=0,tries=0,holds=0;uint32_t pausedMs=0;uint64_t resumedUs=0,leftUs=0;double fallbacks=0,onUdp=0;};
  const auto count=[](const Link& link,uint32_t reason,uint32_t cause){int n=0;for(size_t k=0;k<link.records.size();++k)n+=link.records[k]==std::pair{udpPathHeld,reason}&&link.causes[k]==cause;return n;};
  const auto asked=[](const Link& link){return link.keyFrames+int(link.recoveries.size());};
  const auto scan=[&](int awayMs,int phase,bool held,bool reports,int lagMs,bool deadAfter=false,bool udpDead=false,int inFlightMs=0){
    Link link;link.wssFeedback=true;auto pts=onUdp(link);play(link,600,pts);link.step(phase);
    Seen seen;const int before=asked(link);
    if(inFlightMs)link.pings.push_back(link.now+uint64_t(inFlightMs)*1000);
    link.away=true;link.downCut=!held;link.brokerCut=true;
    for(int ms=0;ms<awayMs;ms+=16){pts+=16667;if(!route(link,video(pts)))seen.left=true;link.step(16);}
    seen.askedAway=asked(link)-before;
    link.downCut=deadAfter||udpDead;link.upCut=udpDead;if(!reports||udpDead)link.heldUp.clear();if(deadAfter||udpDead)link.heldDown.clear();link.back();
    const auto returned=link.now,newest=pts;int answered=asked(link);
    for(int ms=0;ms<3000;ms+=16){
      if(ms>=lagMs)link.brokerCut=false;
      const bool key=asked(link)>answered;answered=asked(link);
      pts+=16667;if(!route(link,video(pts,key))){if(!seen.left)seen.leftUs=link.now-returned;seen.left=true;}link.step(16);
      if(!seen.resumedUs&&!link.client.delivered.empty()&&link.client.delivered.back().pts>newest)seen.resumedUs=link.now-returned;
    }
    seen.askedAfter=asked(link)-before-seen.askedAway;seen.tries=count(link,udpPathSilent,3);seen.holds=count(link,udpPathSilent,1);
    for(size_t k=0;k<link.records.size();++k)if(link.records[k]==std::pair{udpPathHeld,uint32_t(udpPathPaused)})seen.pausedMs=link.causes[k];
    seen.fallbacks=link.stat("udpFallbacks");seen.onUdp=link.stat("udpPath");return seen;
  };
  for(const int awayMs:{500,850,950,1050,1300,1700,2500})for(const int phase:{0,20,40,60,80})for(const bool held:{true,false})for(const bool reports:{true,false})for(const int lagMs:{0,250}){
    const auto seen=scan(awayMs,phase,held,reports,lagMs);
    require(!seen.left&&seen.fallbacks==0&&seen.onUdp==1,"A pause of the client's network sent the stream to WebSocket");
    require(seen.askedAway==0&&seen.tries==0,"A key frame was asked for into a paused network");
    // What it costs after: the frames it dropped (one request, a second when the first answer's report is still on its way).
    require(seen.askedAfter<=(held?1:2),"A pause cost more key frames than its own loss");
    require(seen.resumedUs&&seen.resumedUs<=1500000,"The picture did not come back within a second and a half of the network");
    // Recorded: the hold once it has lasted the second that silence is allowed, and how long no report came.
    if(awayMs>=1300)require(seen.holds==1,"A pause of over a second was not recorded as held once");
    if(awayMs<=850&&reports)require(seen.holds==0,"A pause under a second was recorded as held");
    if(awayMs>=850)require(seen.pausedMs>=uint32_t(awayMs)&&seen.pausedMs<=uint32_t(awayMs)+250,"The length of a pause was not recorded");
    // Half a second away is under what is recorded, unless its reports were lost as well (unheard up to 0.2 s longer).
    else require(seen.pausedMs==0||(!reports&&seen.pausedMs>=udpPauseRecordUs/1000&&seen.pausedMs<=uint32_t(awayMs)+250),"A short pause was recorded");
  }
  ++passed;
  // The network is back but the path to the client is not (its reports come, nothing arrives): one second, then WebSocket.
  for(const int awayMs:{950,1700}){
    const auto seen=scan(awayMs,40,true,true,0,true);
    require(seen.left&&seen.fallbacks==1&&seen.askedAway==0,"A path that stayed dead after a pause was held on UDP");
  }
  ++passed;
  // The network is back and UDP is not, either way: nothing arrives, so the client reports on neither channel,
  // and its ping says it is there. The one it wrote while away is heard as soon as the broker channel is, and
  // the stream leaves half a second later; after a pause under a second the next ping is the one that counts.
  for(const int awayMs:{500,950,1300,1700,2500})for(const int phase:{0,40,80})for(const int lagMs:{0,250}){
    const auto seen=scan(awayMs,phase,true,true,lagMs,false,true);
    require(seen.left&&seen.fallbacks==1&&seen.askedAway==0&&seen.tries==0,"UDP dead both ways after a pause was held on UDP");
    require(seen.leftUs>=450000&&seen.leftUs<=(awayMs>=1300?uint64_t(lagMs)*1000+650000:2200000),"UDP dead after a pause was not left half a second after the client's ping");
  }
  ++passed;
  // A ping written just before the pause and heard well into it (a slow broker channel) is not the client back.
  for(const int awayMs:{950,1300,1700,2500})for(const int phase:{0,40})for(const int inFlightMs:{300,800}){
    const auto seen=scan(awayMs,phase,true,true,0,false,false,inFlightMs);
    require(!seen.left&&seen.fallbacks==0&&seen.onUdp==1&&seen.askedAway==0&&seen.tries==0,"A ping from before a pause ended its hold");
  }
  ++passed;
}
// return-late-v1 (udp_return_late.hpp): the way to the client works, what it sends arrives late.
void returnLate(){
  // The rule itself, report by report: a datagram every 10 ms, a report every 100 ms.
  struct Feed {UdpReturnLate late;uint64_t now=10000000,sent=100;uint32_t received=100;
    bool step(uint64_t us,uint64_t left,uint32_t arrived){now+=us;sent+=left;received+=arrived;return late.report(now,sent,received);}
    void calm(){for(int n=0;n<10;++n)require(!step(100000,10,10),"Reports on time read as a silence");}
    bool known()const{return late.patience(now,7)==UdpReturnLate::patienceUs;}};
  {Feed f;f.calm();require(!f.known(),"Reports on time made the way back late");
    // 1.2 s of reports arrive together, each with ten more: proven at the third that says everything arrived.
    bool proven=f.step(1200000,120,10);for(int n=0;n<11;++n)proven=f.step(0,0,10)||proven;require(proven&&f.known(),"Late reports that say everything arrived proved nothing");
    f.now+=UdpReturnLate::rememberUs-1;require(f.known(),"The memory ended early");f.now+=1;require(!f.known(),"The memory did not end");}
  {Feed f;f.calm();require(!f.step(1200000,120,120)&&!f.step(100000,10,10)&&f.step(100000,10,10),"Reports lost rather than late proved nothing though everything arrived");}
  {Feed f;f.calm();bool proven=f.step(1200000,120,0);for(int n=0;n<10;++n)proven=f.step(0,0,0)||proven;proven=f.step(0,0,120)||proven;for(int n=0;n<8;++n)proven=f.step(100000,10,10)||proven;
    require(!proven&&!f.known(),"A network that held both ways read as a late way back");}
  {Feed f;f.calm();bool proven=f.step(1200000,120,5);for(int n=0;n<11;++n)proven=f.step(0,0,8)||proven;for(int n=0;n<8;++n)proven=f.step(100000,10,10)||proven;
    require(!proven&&!f.known(),"A silence in which a fifth was lost proved the way out");}
  {Feed f;f.calm();bool proven=f.step(400000,40,40);for(int n=0;n<8;++n)proven=f.step(100000,10,10)||proven;require(!proven,"A silence under half a second was judged");}
  {Feed f;f.calm();bool proven=f.step(1200000,2,1);for(int n=0;n<3;++n)proven=f.step(0,0,n?0:1)||proven;require(!proven,"Two datagrams proved a path");}
  // What it allows: one return for the silence it left for, within ten seconds, once in the memory's time.
  {Feed f;require(!f.late.mayReturn(f.now),"A return without a departure");f.late.left(f.now);require(f.late.mayReturn(f.now+9999999)&&!f.late.mayReturn(f.now+9999999),"The return is one and within ten seconds");
    f.late.left(f.now+20000000);require(!f.late.mayReturn(f.now+21000000),"A second return in the memory's time");
    f.late.left(f.now+700000000);require(!f.late.mayReturn(f.now+710000000)&&f.late.mayReturn(f.now+709000000),"The next return did not come after the memory's time");}
  ++passed;
  // The pause's patience: a silence on UDP alone is held that long, and only beyond half a second is it the patience's.
  {UdpPathPause pause;const uint64_t t=10000000,four=UdpReturnLate::patienceUs;
    auto step=pause.step(t+300000,t,t+290000,0,false,four);require(step.hold&&!step.patient,"A silence on UDP alone was not held with the way back known late");
    step=pause.step(t+900000,t,t+890000,0,true,four);require(step.hold&&step.patient,"What the patience held was not named");
    require(pause.step(t+4299999,t,t+4290000,0,true,four).hold&&!pause.step(t+4300000,t,t+4290000,0,true,four).hold,"The patience is not four seconds");
    UdpPathPause ended;(void)ended.step(t+300000,t,t+290000,0,false,four);step=ended.step(t+2000000,t+2000000,t+1990000,0,true,four);require(!step.hold&&step.again&&step.endedUs==2000000,"A silence the patience held did not end as one");++passed;}
  const auto row=[](const Link& link,uint32_t stage,uint32_t reason){for(size_t k=link.records.size();k--;)if(link.records[k]==std::pair{stage,reason})return int(link.causes[k]);return -1;};
  const auto leaves=[](const Link& link){return std::count_if(link.records.begin(),link.records.end(),[](const auto& r){return r.first==udpPathOnWss;});};
  // As the app sees it: pictures go on, the reports and the broker channel are held for `ms`, then arrive together.
  struct Played {bool left=false;};
  const auto hold=[&](Link& link,uint64_t& pts,int ms,bool broker){
    link.upHeld=true;link.brokerCut=broker;int answered=link.keyFrames;Played seen;
    const auto frame=[&]{const bool key=link.keyFrames>answered;answered=link.keyFrames;pts+=16667;const bool udp=route(link,video(pts,key));if(!udp){seen.left=true;if(key)link.client.receiver->keyFrameOtherPath();}link.step(16);};
    for(int at=0;at<ms;at+=16)frame();
    link.brokerCut=false;link.back();for(int at=0;at<2000;at+=16)frame();return seen;};
  for(const bool broker:{false,true}){
    Link link;link.wssFeedback=true;auto pts=onUdp(link);play(link,1500,pts);
    // The first silence: nothing is known, it leaves as before. The reports then say that everything arrived.
    auto seen=hold(link,pts,2300,broker);require(broker||seen.left,"Fixture: the first silence left UDP");
    require(link.stat("udpPath")==1,"A stream that left for a silence of the reports alone did not come back at once");
    if(seen.left){require(leaves(link)==1,"Fixture: one departure");const int away=row(link,udpPathOnUdp,udpPathReturnLate);require(away>0&&away<1600,"The return was not recorded with how long media was away");}
    // From now on it stays.
    const auto before=leaves(link);
    for(const int ms:{700,1300,2200,3500}){seen=hold(link,pts,ms,broker);require(!seen.left,"A silence of the reports alone left UDP though the way back is known to be late");}
    require(leaves(link)==before&&link.stat("udpPath")==1,"UDP was left");// With the broker channel held as long, neither is heard: a pause as before, and named one.
    const int kept=row(link,udpPathHeld,broker?udpPathPaused:udpPathReturnLate);require(kept>=3500&&kept<=3800,"The silence it stayed through was not recorded with its length");
    // Then UDP dies for good: it is left when the patience is used up, and waits for its backoff like any other.
    link.upCut=link.downCut=true;const auto dead=link.now;while(link.stat("udpPath")==1&&link.now-dead<9000000){pts+=16667;route(link,video(pts));link.step(16);}
    require(link.stat("udpPath")==0&&link.now-dead>=4000000&&link.now-dead<=5600000,"A dead path was not left after the patience");
    link.upCut=link.downCut=false;link.client.receiver->keyFrameOtherPath();const int asked=link.keyFrames;link.step(20000);require(link.keyFrames==asked&&link.stat("udpPath")==0,"A dead path was tried again inside its backoff");
    // The first departure was forgiven: this one waits the first backoff, 30 s.
    if(!broker)require(link.stepUntil([&]{return link.keyFrames>asked;},13000),"A forgiven departure still doubled the backoff");
    ++passed;
  }
  // A network that held both ways is a pause and no late way back: UDP dead after it is left as soon as ever.
  {Link link;link.wssFeedback=true;auto pts=onUdp(link);play(link,1500,pts);link.away=link.brokerCut=true;for(int at=0;at<1300;at+=16){pts+=16667;route(link,video(pts));link.step(16);}
    link.brokerCut=false;link.back();play(link,1500,pts);require(link.stat("udpPath")==1&&row(link,udpPathHeld,udpPathPaused)>0&&row(link,udpPathHeld,udpPathReturnLate)<0,"Fixture: a pause that was held through");
    link.upCut=link.downCut=true;const auto dead=link.now;while(link.stat("udpPath")==1&&link.now-dead<9000000){pts+=16667;route(link,video(pts));link.step(16);}
    require(link.stat("udpPath")==0&&link.now-dead<=3000000,"A pause made the Host patient with a dead path");++passed;}
}
void retry(){
  Link link;auto pts=onUdp(link);play(link,300,pts);link.step(50);
  const auto fail=[&]{link.upCut=link.downCut=true;const auto before=link.records.size();require(link.stepUntil([&]{return link.records.size()>before;},1500),"No fallback");require(link.records.back()==std::pair{udpPathOnWss,uint32_t(udpPathSilent)},"Wrong fallback");return link.now;};
  // The client sees the forced IDR on WebSocket, as the path rule says.
  const auto wssKey=[&]{pts+=1000;require(!route(link,video(pts,true)),"The forced IDR went on UDP");link.client.receiver->keyFrameOtherPath();};
  // One grant, one binding: nothing but this binding delivering again can bring UDP back,
  // here an outage outliving the backoff.
  auto left=fail();wssKey();link.step(40000);int forced=link.keyFrames;require(link.now-left>=30000000,"Test timing");require(link.keyFrames==forced&&!route(link,video(pts+1)),"A retry ran with the binding still dead");
  link.upCut=link.downCut=false;link.armed();pts+=1000;
  const auto before=link.client.delivered.size();const auto key=video(pts,true);require(route(link,key),"The retry's key frame stayed on WebSocket");play(link,3000,pts);
  require(link.client.delivered.size()>before+100&&link.client.delivered[before].bytes==key,"Video did not resume on the same grant");require(link.stat("udpPath")==1&&link.stat("udpFallbacks")==1,"The retry fell back");++passed;
  // The second failure waits 60 s, not 30, with the binding fine the whole time.
  left=fail();wssKey();link.upCut=link.downCut=false;forced=link.keyFrames;
  link.step(59000);require(link.keyFrames==forced,"The backoff did not double");link.armed();require(link.now-left>=60000000,"The doubled backoff was not waited out");pts+=1000;require(route(link,video(pts,true)),"The second retry did not switch");play(link,300,pts);link.step(50);
  // An outage that swallowed frames: nothing the client reports can move the Sender's clock
  // while the path is down, so it is as old as the outage when the retry starts. The key
  // frame still gets its second.
  {Link swallowed;auto at=onUdp(swallowed);play(swallowed,300,at);swallowed.step(50);swallowed.upCut=swallowed.downCut=true;uint64_t gone=0;
    for(int ms=0;ms<1500&&!gone;ms+=16){at+=16667;if(!route(swallowed,video(at)))gone=swallowed.now;swallowed.step(16);}require(gone,"No fallback under load");
    at+=1000;require(!route(swallowed,video(at,true)),"The forced IDR went on UDP");swallowed.client.receiver->keyFrameOtherPath();swallowed.upCut=swallowed.downCut=false;
    const int asked=swallowed.keyFrames;require(swallowed.stepUntil([&]{return swallowed.keyFrames>asked;},31000),"No retry after the backoff");at+=1000;require(route(swallowed,video(at,true)),"The retry's key frame stayed on WebSocket");
    play(swallowed,1500,at);require(swallowed.stat("udpPath")==1&&swallowed.stat("udpFallbacks")==1,"A retry fell back on the outage's old clock");++passed;}
  // Doubling stops at 5 minutes.
  for(const uint64_t wait:{120000000ull,240000000ull,300000000ull,300000000ull}){
    left=fail();wssKey();link.upCut=link.downCut=false;forced=link.keyFrames;link.step(int(wait/1000)-1000);require(link.keyFrames==forced,"Retried inside the backoff");link.armed();require(link.now-left<=wait+1000000,"The backoff ran past its cap");pts+=1000;require(route(link,video(pts,true)),"Later retry");play(link,300,pts);link.step(50);
  }
  ++passed;
}
// Ten good minutes on UDP end what was before: the next wait is the first one again. Nine do not, and neither a new stream's moment on
// WebSocket nor a network that was away begins them anew.
void goodMinutes(){
  Link link;link.wssFeedback=true;auto pts=onUdp(link);play(link,600,pts);
  // UDP dies and works again at once: how many seconds the stream stays on WebSocket.
  const auto away=[&]{
    link.upCut=link.downCut=true;const auto gone=link.stat("udpFallbacks");require(link.stepUntil([&]{return link.stat("udpFallbacks")>gone;},4000),"No fallback");const auto left=link.now;
    pts+=1000;require(!route(link,video(pts,true)),"The forced IDR went on UDP");link.client.receiver->keyFrameOtherPath();link.upCut=link.downCut=false;
    const int forced=link.keyFrames;require(link.stepUntil([&]{return link.keyFrames>forced;},310000),"UDP was not tried again");const auto waited=(link.now-left+500000)/1000000;
    pts+=1000;require(route(link,video(pts,true)),"The retry's key frame stayed on WebSocket");play(link,1000,pts);return waited;};
  require(away()==30&&away()==60&&away()==120,"Fixture: the wait doubles");
  link.step(540000);require(away()==240,"Nine minutes on UDP ended the doubling");
  link.step(300000);auto info=streamInfo;link.path.outgoing(true,info);pts+=1000;require(!route(link,video(pts,true)),"The new stream's first IDR went on UDP");link.client.receiver->keyFrameOtherPath();link.armed();
  pts+=1000;require(route(link,video(pts,true)),"The path did not come back after the new stream");play(link,1000,pts);
  link.away=link.brokerCut=true;play(link,1300,pts);link.brokerCut=false;link.back();play(link,1500,pts);require(link.stat("udpPath")==1,"Fixture: a pause that was held through");
  link.step(297000);require(away()==30,"Ten good minutes on UDP did not end the doubling");require(away()==60,"The wait does not double any more");++passed;
}
void legEnds(){
  {Link link;onUdp(link);const int before=link.keyFrames;link.path.ended();require(!route(link,video(9000))&&link.keyFrames==before+1&&link.hasRecord(udpPathOnWss,udpPathSocketFailed)&&!link.paths.back(),"A dead leg left media on UDP");++passed;}
  // A leg closed on UDP hands media back at a forced IDR, then nothing reaches the session.
  {Link link;onUdp(link);const int before=link.keyFrames;link.path.detach();require(link.keyFrames==before+1&&!link.paths.back()&&!route(link,video(9000)),"A closed leg kept media on UDP");
    const auto paths=link.paths.size();const auto records=link.records.size();link.path.ended();require(link.keyFrames==before+1&&link.paths.size()==paths&&link.records.size()==records,"The session was called after detach");++passed;}
  {Link link;require(!route(link,video(1,true)),"First IDR");link.handshake();link.armed();link.path.detach();require(!route(link,video(2,true)),"A closed leg took a key frame");link.step(1500);require(link.keyFrames==1&&link.paths.empty(),"A closed leg armed again");++passed;}
  {Link link;link.path.ended();require(!route(link,video(1,true))&&link.keyFrames==0&&link.records.empty(),"A leg that never carried media reported a change");++passed;}
}
void tooLarge(){
  const auto huge=core::maxMessageBytes+1;
  {Link link;auto pts=onUdp(link);const int before=link.keyFrames;require(!route(link,video(pts+1,false,huge)),"An oversized P-frame took UDP");link.step(2);require(link.keyFrames==before+1&&link.hasRecord(udpPathOnWss,udpPathTooLarge),"An oversized P-frame forced no IDR");require(!route(link,video(pts+2)),"UDP kept the stream");++passed;}
  {Link link;auto pts=onUdp(link);const int before=link.keyFrames;require(!route(link,video(pts+1,true,huge)),"An oversized key frame took UDP");link.step(2);require(link.keyFrames==before&&link.hasRecord(udpPathOnWss,udpPathTooLarge),"An oversized key frame forced another");++passed;}
  {Link link;require(!route(link,video(1,true)),"First IDR");link.handshake();link.armed();require(!route(link,video(2,true,huge)),"An oversized key frame switched");link.step(2);const int before=link.keyFrames;link.step(5000);require(link.keyFrames==before,"An oversized key frame did not back off");++passed;}
  {Link link;auto pts=onUdp(link);require(!route(link,media(2,false,pts+1,core::fragmentPayload*core::maxAudioFragments)),"Oversized audio took UDP");require(route(link,video(pts+2)),"Oversized audio moved the path");++passed;}
}
// Sound sent again (udp_media.hpp audioRepeats): only where stream.info says the packets are Opus.
void soundAgain(){
  const auto info=[](const char* format){return textBytes(std::string(R"({"type":"stream.info","codec":"h264","audio":{"sampleRate":48000,"channels":2,"format":")")+format+R"(","available":true},"epoch":1})");};
  const auto sounds=[](const Link& link){std::vector<uint64_t> out;for(const auto& message:link.client.delivered)if(!message.video)out.push_back(message.pts);return out;};
  // Five packets 10 ms apart; everything sent with the third is lost. The fourth brings the second and the third
  // before itself: the client has the third one packet late and in order (its decoder drops the numbers it had).
  {Link link;auto opus=info("opus");require(!link.path.outgoing(true,opus),"stream.info was taken");auto pts=onUdp(link);link.client.delivered.clear();
    for(uint64_t n=1;n<=5;++n){link.downCut=n==3;require(route(link,media(2,false,pts+n,160)),"Sound stayed on WebSocket");link.step(10);}
    require(sounds(link)==std::vector<uint64_t>({pts+1,pts+1,pts+2,pts+2,pts+3,pts+4,pts+3,pts+4,pts+5}),"Opus sound was not sent again with the next two, oldest first");++passed;}
  // PCM has no numbers: a second copy would be played twice, so there is none.
  for(const char* format:{"s16le",""}){Link link;auto plain=*format?info(format):streamInfo;link.path.outgoing(true,plain);auto pts=onUdp(link);link.client.delivered.clear();
    for(uint64_t n=1;n<=5;++n){require(route(link,media(2,false,pts+n,160)),"Sound stayed on WebSocket");link.step(10);}
    require(sounds(link)==std::vector<uint64_t>({pts+1,pts+2,pts+3,pts+4,pts+5}),"Sound that is not Opus was sent again");++passed;}
}
// sound-over-size-v1: the picture changes its size. Its sound goes on over UDP until the new stream.info, also where changes follow
// each other so fast that the picture is on WebSocket still; nothing else of the path moves, and without a change all is as it was.
void soundOverSize(){
  const auto info=textBytes(R"({"type":"stream.info","codec":"h264","audio":{"sampleRate":48000,"channels":2,"format":"opus","available":true},"epoch":1})"),accepted=textBytes(R"({"type":"stream.resize.accepted","sessionId":"s","epoch":2})"),failed=textBytes(R"({"type":"stream.resize.failed","sessionId":"s","epoch":2})");
  const auto say=[](Link& link,const Bytes& text){auto copy=text;require(!link.path.outgoing(true,copy)&&copy==text,"A word of the stream was changed or taken");};
  const auto sounds=[](const Link& link){std::map<uint64_t,int> out;for(const auto& message:link.client.delivered)if(!message.video)++out[message.pts];return out;};
  {Link link;say(link,info);auto pts=onUdp(link);play(link,2000,pts);
    // The first change: the path is UDP.
    say(link,accepted);link.client.delivered.clear();for(uint64_t n=1;n<=30;++n){require(route(link,media(2,false,pts+n,160)),"Sound of the epoch the client has left UDP during a change");link.step(10);}
    require(sounds(link).size()==30,"Sound during a change did not arrive");
    say(link,info);require(!route(link,media(2,false,pts+40,160)),"Sound after the new stream.info went ahead of its first key frame");
    // Its first key frame is the WebSocket's, and the sound follows it there as ever; then the next change comes, before the path is back.
    require(!route(link,video(pts+41,true)),"The first key frame left WebSocket");require(!route(link,media(2,false,pts+42,160)),"Without a change sound went on UDP before the picture");link.step(20);
    say(link,accepted);const int keys=link.keyFrames;const auto paths=link.paths.size();link.client.delivered.clear();
    for(uint64_t n=1;n<=30;++n){require(route(link,media(2,false,pts+50+n,160)),"Sound of a change that follows at once stayed on WebSocket, where the relay drops it");link.step(10);}
    {const auto came=sounds(link);require(std::distance(came.lower_bound(pts+51),came.end())==30,"Sound during the second change did not arrive");};require(!route(link,video(pts+90)),"A picture went on UDP without a key frame");
    require(link.paths.size()==paths&&link.keyFrames<=keys+1,"Sound moved the picture's path");
    // A change that failed: as before it.
    say(link,failed);require(!route(link,media(2,false,pts+91,160)),"Sound stayed on UDP after a change that failed");
    require(link.stat("udpFallbacks")==0,"A change of the size counted as a failure");}
  // A path that does not work, or one that was never proven, takes no sound either.
  {Link link;say(link,info);require(!route(link,video(1,true)),"First IDR");say(link,accepted);require(!route(link,media(2,false,2,160)),"Sound went on a path without keys");
    link.handshake();link.step(5);require(!route(link,media(2,false,3,160)),"Sound went on a path that nothing has come over yet");}
  {Link link;say(link,info);auto pts=onUdp(link);play(link,1000,pts);link.upCut=link.downCut=true;link.step(3000);require(link.hasRecord(udpPathOnWss,udpPathSilent),"The path did not fall back");
    say(link,accepted);require(!route(link,media(2,false,pts+1,160)),"Sound went on a path that is cut");}
  ++passed;
}
void stalledLeg(){
  // The leg stops pumping: the pipe reader never waits, and asks for the IDR itself.
  Link link;auto pts=onUdp(link);const int before=link.keyFrames;size_t taken=0;
  for(;taken<64;++taken)if(!route(link,video(pts+taken+1,false,1024*1024)))break;
  require(taken>=8&&taken<20&&link.keyFrames==before+1,"A stalled leg was not bounded, or asked no IDR");require(!route(link,video(pts+100)),"UDP kept taking media");
  link.step(2);require(link.hasRecord(udpPathOnWss,udpPathStalled)&&!link.paths.back(),"The stall was not recorded");++passed;
}
void hostile(){
  // Before keys there is nothing to verify with, so nothing is read at all.
  {Link link;link.path.probePassed();for(const auto& plain:{feedbackPlain(1),keyframePlain(streamEpoch),nackPlain(1)}){const auto bytes=forged(plain,1);link.path.received(bytes,link.now);}link.step(50);require(link.keyFrames==0&&link.wire==0&&link.samples.empty(),"A datagram acted before keys");++passed;}
  // Everything right but the key, including the live challenge: no proof.
  {Link link;require(!route(link,video(1,true)),"First IDR");link.handshake();link.upCut=true;require(link.stepUntil([&]{return link.client.opened>0;},300),"No TAIL");
    core::DirectionKey other;std::fill_n(other.key.data(),core::keyBytes,uint8_t(0x5a));other.ready=true;core::Sealer wrong(other,clientLeg);
    const auto echo=feedbackPlain(link.client.challenge);Bytes sealedWrong(core::maxDatagram);sealedWrong.resize(wrong.seal(echo.data(),echo.size(),sealedWrong.data()));
    for(uint64_t n=1;n<=3;++n){link.path.received(forged(echo,n),link.now);link.path.received(sealedWrong,link.now);}
    Bytes tampered=link.client.seal(echo);tampered[core::headerBytes]^=1;link.path.received(tampered,link.now);
    const Bytes empty;link.path.received(empty,link.now);link.path.received(std::vector<uint8_t>(16,3),link.now);link.path.received(std::vector<uint8_t>(1200,3),link.now);link.path.received(std::vector<uint8_t>(5000,3),link.now);
    link.step(50);require(link.keyFrames==0&&!route(link,video(2,true)),"A forged FEEDBACK proved the address");
    // Control: the same plaintext, sealed, proves it.
    link.path.received(link.client.seal(echo),link.now);link.step(2);require(link.keyFrames==1,"The control FEEDBACK did not prove the address");++passed;}
  // On UDP: FEEDBACK, NACK and KEYFRAME without the key move nothing; with it they do.
  {Link link;auto pts=onUdp(link);play(link,100,pts);link.step(20);const auto retransmits=link.stat("udpRetransmits");const int keys=link.keyFrames;const auto samples=link.samples.size();
    link.upCut=true;  // only what this test hands over
    uint64_t sequence=1ull<<40;const auto attack=[&]{link.path.received(forged(feedbackPlain(link.client.challenge,1,1),sequence++),link.now);link.path.received(forged(nackPlain(1),sequence++),link.now);link.path.received(forged(keyframePlain(streamEpoch),sequence++),link.now);};
    attack();link.step(2);require(link.stat("udpRetransmits")==retransmits&&link.keyFrames==keys&&link.samples.size()==samples,"A forged control acted");
    // A forged FEEDBACK cannot hold the path open either.
    uint64_t left=0;for(int ms=0;ms<1500&&!left;ms+=16){attack();pts+=16667;if(!route(link,video(pts)))left=link.now;link.step(16);}require(left,"Forged FEEDBACK kept a dead path alive");++passed;}
  {Link link;auto pts=onUdp(link);play(link,100,pts);link.step(20);link.upCut=true;const int keys=link.keyFrames;
    link.path.received(link.client.seal(nackPlain(1)),link.now);link.step(50);require(link.stat("udpRetransmits")>=1,"The sealed control NACK was not answered");
    const auto sealed=link.client.seal(keyframePlain(streamEpoch));link.path.received(sealed,link.now);require(link.keyFrames==keys+1,"The sealed control KEYFRAME was not answered");
    link.step(500);link.path.received(sealed,link.now);require(link.keyFrames==keys+1,"A replayed KEYFRAME acted");++passed;}
  {Link link;auto pts=onUdp(link);play(link,100,pts);link.step(20);link.upCut=true;const auto sealed=link.client.seal(feedbackPlain(link.client.challenge,5,uint32_t(link.stat("udpDatagrams"))+1));const auto samples=link.samples.size();link.path.received(sealed,link.now);require(link.samples.size()==samples+1,"The control FEEDBACK was not counted");link.path.received(sealed,link.now);require(link.samples.size()==samples+1,"A replayed FEEDBACK counted");++passed;}
}
void keyframeRequests(){
  Link link;auto pts=onUdp(link);play(link,100,pts);link.step(20);link.upCut=true;const int keys=link.keyFrames;
  link.path.received(link.client.seal(keyframePlain(streamEpoch+1)),link.now);require(link.keyFrames==keys,"A KEYFRAME of another epoch forced an IDR");
  link.path.received(link.client.seal(keyframePlain(streamEpoch)),link.now);require(link.keyFrames==keys+1,"A KEYFRAME of this epoch forced no IDR");
  for(int n=0;n<50;++n)link.path.received(link.client.seal(keyframePlain(streamEpoch)),link.now);require(link.keyFrames==keys+1,"KEYFRAMEs were not rate limited");
  link.step(core::keyframeIntervalUs/1000);link.path.received(link.client.seal(keyframePlain(streamEpoch)),link.now);require(link.keyFrames==keys+2,"The client's repeat was starved by the limit");++passed;
  // While a key frame is on its way the request is already answered.
  {Link busy;auto at=onUdp(busy);busy.step(400);const int asked=busy.keyFrames;require(route(busy,video(at+1,true,300000)),"Key frame");busy.step(2);busy.path.received(busy.client.seal(keyframePlain(streamEpoch)),busy.now);require(busy.keyFrames==asked,"A KEYFRAME during a key frame forced a second IDR");++passed;}
  // Off UDP, WebSocket has its own way to ask.
  {Link wss;require(!route(wss,video(1,true)),"First IDR");wss.handshake();wss.upCut=true;require(wss.stepUntil([&]{return wss.client.opened>0;},300),"No TAIL");wss.path.received(wss.client.seal(feedbackPlain(wss.client.challenge)),wss.now);wss.step(2);require(wss.keyFrames==1,"Arming");wss.path.received(wss.client.seal(keyframePlain(streamEpoch)),wss.now);require(wss.keyFrames==1,"A KEYFRAME acted off UDP");++passed;}
}
// LOSS: the encoder is asked to code from the client's last good frame, the KEYFRAME
// that came with it is merged, and the marked answer reaches the client as a recovery
// frame that ends its wait. Unanswered, the stream still gets an IDR: each repeat of the client
// is a LOSS acted on again (and its KEYFRAME merged again), so it is the path's own rule that
// asks, once no picture was made whole for a second (decide, cause 3).
void lossAnswers(){
  const auto lose=[](Link& link,uint64_t& pts){
    // Downlink gone for a few frames and their repairs, then the uplink too, past the deadline.
    link.downCut=true;play(link,80,pts);link.downCut=false;link.upCut=true;play(link,120,pts);link.upCut=false;
  };
  {Link link;auto pts=onUdp(link);play(link,300,pts);link.step(20);
    const uint64_t good=link.client.delivered.back().pts;const int keys=link.keyFrames;
    lose(link,pts);require(link.stepUntil([&]{return !link.recoveries.empty();},700),"No LOSS reached the encoder");
    require(link.recoveries==std::vector<uint64_t>{good},"The encoder was not told the client's last good frame");
    link.step(20);require(link.keyFrames==keys,"The KEYFRAME that came with the LOSS forced an IDR");
    require(link.client.receiver->awaitingRecovery(),"Fixture: the client is not waiting for a recovery");
    pts+=16667;auto answer=video(pts,false,3000);require(link.path.outgoing(false,answer,true),"The answer left UDP");
    require(link.stepUntil([&]{return !link.client.receiver->awaitingKey();},200)&&link.client.delivered.back().pts==pts,"The marked answer did not end the client's wait");
    play(link,300,pts);require(link.keyFrames==keys&&link.client.delivered.back().pts==pts&&link.stat("udpRecoveries")==1,"Video did not go on after the recovery, or it cost an IDR");
    require(link.stat("udpFallbacks")==0,"A loss answered by recovery fell back");++passed;}
  {Link link;auto pts=onUdp(link);play(link,300,pts);link.step(20);const int keys=link.keyFrames;
    lose(link,pts);require(link.stepUntil([&]{return !link.recoveries.empty();},700),"No LOSS reached the encoder");
    // The worker never answers. Since the client repeats a LOSS after a tenth of a second (not half
    // a second), the first one comes sooner after the cut and the second of silence ends later
    // after it: up to a second from the LOSS, not 0.7 s.
    require(link.stepUntil([&]{return link.keyFrames>keys;},1200),"An unanswered LOSS left the client without an IDR");++passed;}
  {Link link;auto pts=onUdp(link);play(link,100,pts);link.step(20);link.upCut=true;
    Bytes loss(core::lossBytes);loss[0]=core::kindLoss;core::put16(&loss[2],streamEpoch);core::put64(&loss[8],pts);
    link.path.received(forged(loss,1ull<<41),link.now);require(link.recoveries.empty(),"A forged LOSS reached the encoder");
    core::put16(&loss[2],streamEpoch+1);link.path.received(link.client.seal(loss),link.now);require(link.recoveries.empty(),"A LOSS of another epoch reached the encoder");
    core::put16(&loss[2],streamEpoch);core::put64(&loss[8],0);link.path.received(link.client.seal(loss),link.now);require(link.recoveries.empty(),"A LOSS naming no frame reached the encoder");
    core::put64(&loss[8],pts);for(int n=0;n<20;++n)link.path.received(link.client.seal(loss),link.now);require(link.recoveries.size()==1,"LOSS was not rate limited");++passed;}
}
// tiles-keep-v1: with a LOSS the session hears, before `recover`, which tile packet the client
// did not take; the tile packet that names what it follows passes the client's wait and the
// plain ones sent meanwhile do not.
Bytes tiles(uint64_t pts,uint32_t sequence,bool named){
  Bytes bytes=media(1,false,pts,(named?28:24)+60);bytes[12]='T';bytes[13]='S';bytes[14]='L';bytes[15]=named?'2':'1';
  for(int n=0;n<4;++n)bytes[20+n]=uint8_t(sequence>>(8*n));return bytes;
}
// The switch waits for the tiles of a new stream to be through, and not for ever.
void tilesFirst(){
  {Link link;require(!route(link,video(1000,true)),"The first IDR did not stay on WebSocket");link.handshake();
    uint32_t n=0;for(int at=0;at<1500;at+=50){require(!route(link,tiles(2000+at,++n,false)),"A tile packet left WebSocket before the switch");link.step(50);}
    require(link.keyFrames==0,"The switch was asked for between two tile packets");
    link.step(150);require(link.keyFrames==0,"The switch did not wait for the last tile packet to arrive");
    link.step(60);require(link.keyFrames==1,"The switch did not follow the tiles");require(route(link,video(9000,true)),"The armed key frame did not go on UDP");++passed;}
  {Link link;require(!route(link,video(1000,true)),"The first IDR did not stay on WebSocket");link.handshake();
    uint32_t n=0;int at=0;for(;at<6000&&!link.keyFrames;at+=50){route(link,tiles(2000+at,++n,false));link.step(50);}
    require(at>=3500&&at<=4800,"A desktop that never stops sending tiles did not get its switch after four seconds");
    require(link.tileHolds>=3&&link.tileHolds<=5,"The encoder was not asked about once a second to hold its tiles");++passed;}
  // An encoder that does as it is asked (tiles-hold-v1): the switch a quarter of a second later.
  {Link link;require(!route(link,video(1000,true)),"The first IDR did not stay on WebSocket");link.handshake();
    uint32_t n=0;int at=0,asked=-1;for(;at<6000&&!link.keyFrames;at+=10){if(!link.tileHolds)route(link,tiles(2000+at,++n,false));else if(asked<0)asked=at;link.step(10);}
    require(link.tileHolds==1&&asked>=0&&at-asked>=200&&at-asked<=320&&at<=700,"The switch did not follow a hold of the tiles");
    require(route(link,video(9000,true)),"The armed key frame did not go on UDP");++passed;}
  {Link link;require(!route(link,video(1000,true)),"The first IDR did not stay on WebSocket");link.handshake();int at=0;for(;at<2000&&!link.keyFrames;++at)link.step();
    require(at<=500&&!link.tileHolds,"A stream without tiles waited for them");++passed;}
}
void tilesKept(){
  const auto sequences=[](const Link& link){std::vector<uint32_t> out;for(const auto& m:link.client.delivered)if(const uint32_t s=core::tileSequence(m.bytes.data(),m.bytes.size()))out.push_back(s);return out;};
  {Link link;
    // Before the switch tile packets stay on WebSocket, where they arrive.
    require(!route(link,video(1000,true)),"The first IDR did not stay on WebSocket");
    for(uint32_t n=1;n<=3;++n)require(!route(link,tiles(1000+n,n,false)),"A tile packet left WebSocket before the switch");
    link.handshake();link.armed();require(route(link,video(2000,true)),"The armed key frame did not go on UDP");link.step(5);
    uint64_t pts=2000;play(link,200,pts);link.step(20);
    // A still screen: only tile packets. One is lost for good with its repairs; two more follow before the Host hears.
    for(uint32_t n=4;n<=5;++n){pts+=16667;require(route(link,tiles(pts,n,false)),"A tile packet did not go on UDP");link.step(16);}
    require(sequences(link)==std::vector<uint32_t>{4,5},"Fixture: tile packets did not arrive on UDP");
    const uint64_t good=[&]{for(auto it=link.client.delivered.rbegin();it!=link.client.delivered.rend();++it)if(it->video&&!core::tileSequence(it->bytes.data(),it->bytes.size()))return it->pts;return uint64_t(0);}();
    link.downCut=true;pts+=16667;require(route(link,tiles(pts,6,false)),"The tile packet to lose did not go on UDP");link.step(80);link.downCut=false;
    link.upCut=true;for(uint32_t n=7;n<=8;++n){pts+=16667;route(link,tiles(pts,n,false));link.step(16);}link.step(90);link.upCut=false;
    require(link.stepUntil([&]{return !link.recoveries.empty();},700),"No LOSS reached the session");
    require(link.recoveries==std::vector<uint64_t>{good}&&link.tilesLost==std::vector<uint32_t>{6}&&link.tilesAtRecover==std::vector<uint32_t>{6},"The session did not hear, before the LOSS, the tile packet the client did not take");
    require(link.client.receiver->awaitingRecovery()&&sequences(link)==std::vector<uint32_t>{4,5},"Fixture: the client is not waiting, or took a tile packet behind the lost one");
    // The worker's answer: the tile packet that follows 5, then the marked frame.
    pts+=16667;require(route(link,tiles(pts-1,9,true)),"The answer's tile packet left UDP");
    auto answer=video(pts,false,3000);require(link.path.outgoing(false,answer,true),"The answer left UDP");
    require(link.stepUntil([&]{return !link.client.receiver->awaitingKey();},200)&&link.client.delivered.back().pts==pts,"The marked answer did not end the client's wait");
    require(sequences(link)==std::vector<uint32_t>{4,5,9},"The client did not get exactly the tile packet that names what it follows");
    const auto& delivered=link.client.delivered;require(core::tileSequence(delivered[delivered.size()-2].bytes.data(),delivered[delivered.size()-2].bytes.size())==9,"The tile packet did not come right before the answer");
    pts+=16667;route(link,tiles(pts,10,false));link.step(30);
    require(sequences(link)==std::vector<uint32_t>{4,5,9,10}&&link.stat("udpFallbacks")==0,"Tile packets did not go on after the answer");++passed;}
  {Link link;
    // No tile packet ever left on UDP when a video frame is lost: the one after the last that stayed on WebSocket.
    require(!route(link,video(1000,true)),"The first IDR did not stay on WebSocket");
    for(uint32_t n=1;n<=3;++n)require(!route(link,tiles(1000+n,n,false)),"A tile packet left WebSocket before the switch");
    link.handshake();link.armed();require(route(link,video(2000,true)),"The armed key frame did not go on UDP");link.step(5);
    uint64_t pts=2000;play(link,200,pts);link.step(20);
    link.downCut=true;play(link,80,pts);link.downCut=false;link.upCut=true;play(link,120,pts);link.upCut=false;
    require(link.stepUntil([&]{return !link.recoveries.empty();},700)&&link.tilesLost==std::vector<uint32_t>{4}&&link.tilesAtRecover==link.tilesLost,"A LOSS before any tile packet on UDP did not name the one after the last on WebSocket");++passed;}
  {Link link;auto pts=onUdp(link);play(link,200,pts);link.step(20);
    // No tile packet at all: nothing to say, the LOSS goes on as before.
    link.downCut=true;play(link,80,pts);link.downCut=false;link.upCut=true;play(link,120,pts);link.upCut=false;
    require(link.stepUntil([&]{return !link.recoveries.empty();},700)&&link.tilesLost==std::vector<uint32_t>{1},"A LOSS of a stream without tiles named a wrong packet");++passed;}
}
void bitrate(){
  // No FEEDBACK reaches the controller until media is on UDP.
  Link link;link.upDelayUs=20000;require(!route(link,video(1,true)),"First IDR");link.handshake();link.armed();link.step(500);require(link.samples.empty(),"FEEDBACK fed the controller off UDP");
  uint64_t pts=2;require(route(link,video(pts,true)),"Switch");play(link,1000,pts);link.step(50);
  require(link.samples.size()>=8,"FEEDBACK did not reach the controller");
  uint64_t received=0,lost=0,rtts=0;for(const auto& sample:link.samples){received+=sample.received;lost+=sample.lost;if(sample.rtt){++rtts;require(sample.rtt>=19000&&sample.rtt<=22000,"The round trip is not the link's 20 ms");}}
  require(received*2>=uint64_t(link.stat("udpDatagrams"))&&lost==0&&rtts>=4,"FEEDBACK deltas or round trips were wrong");++passed;
  require(link.client.receiver->rttUs()>=19000&&link.client.receiver->rttUs()<=22000,"TAIL did not carry the Host's RTT to the client");++passed;
  // A report the network reordered does not reach the controller: its deltas would wrap.
  {Link late;auto at=onUdp(late);play(late,100,at);late.step(20);late.upCut=true;
   const auto samples=late.samples.size();const uint32_t count=uint32_t(late.stat("udpDatagrams"))+100;
   late.path.received(late.client.seal(feedbackPlain(late.client.challenge,5,count)),late.now);require(late.samples.size()==samples+1,"A new report was not counted");
   late.path.received(late.client.seal(feedbackPlain(late.client.challenge,5,count-50)),late.now);require(late.samples.size()==samples+1,"A reordered report reached the controller");++passed;}
  // office-rate-v1: a report read while the leg ran each millisecond waited for nothing; one that lay in the socket for
  // 40 ms while the leg did not run says so.
  {Link held;auto at=onUdp(held);play(held,300,at);held.step(20);require(held.lates.size()>=2&&std::all_of(held.lates.begin(),held.lates.end(),[](uint32_t late){return late==0;}),"A leg that ran told a wait of its own");
   const auto reports=held.lates.size();held.upCut=true;const auto waiting=held.client.seal(feedbackPlain(held.client.challenge,5,uint32_t(held.stat("udpDatagrams"))+1));held.now+=40000;held.path.received(waiting,held.now);
   require(held.lates.size()==reports+1&&held.lates.back()==40000,"A report that waited here did not say so");++passed;}
  // The pace of bursts is asked with each report and reaches the pacer: 60 Mbps of it at a 20 Mbps target, then 10.
  {Link burst;auto at=onUdp(burst);play(burst,300,at);burst.step(20);require(burst.paceAsked>=2,"The pace was not asked for with the reports");
   const auto sent=[&](int pace){burst.pace=pace;burst.step(150);const auto before=burst.wire;at+=16667;require(route(burst,video(at,false,200000)),"The page did not go on UDP");burst.step(20);const auto count=burst.wire-before;burst.step(300);return count;};
   const auto own=sent(0),slow=sent(10000000),again=sent(0);require(slow*3<own&&again*10>=own*9,"The pace did not reach the pacer, or stayed");++passed;}
  // Its output paces: 15 Mbps of frames pass at a 50 Mbps target and not at 2 Mbps.
  const auto rate=[&](int target){link.target=target;link.step(150);const auto before=link.wire;for(int at=0;at<300;at+=16){pts+=16667;route(link,video(pts,false,30000));link.step(16);}return link.wire-before;};
  const auto high=rate(50000000);const auto low=rate(2000000);require(low*2<high,"setTarget did not reach the pacer");++passed;
  // A refused P-frame is the backlog signal, and asks for the key frame it needs.
  Link slow;slow.target=20000000;auto at=onUdp(slow);slow.target=1000000;play(slow,200,at);const int keys=slow.keyFrames;for(int n=0;n<30;++n){at+=16667;route(slow,video(at,false,300000));slow.step(16);}
  require(slow.backlogs>=1&&slow.keyFrames>keys,"A pacer backlog raised nothing");++passed;
  require(slow.stat("udpBacklogKeys")>=1&&slow.stat("udpClientKeys")==0,"Stats did not count the pacer's key frame request");++passed;
  // A client KEYFRAME request the path honours is counted apart from the pacer's.
  {Link asked;auto from=onUdp(asked);play(asked,100,from);asked.step(600);const int before=asked.keyFrames;
   asked.path.received(asked.client.seal(keyframePlain(1)),asked.now);asked.step(5);
   require(asked.keyFrames==before+1&&asked.stat("udpClientKeys")==1&&asked.stat("udpBacklogKeys")==0,"A client KEYFRAME request was not counted");++passed;}
}
// A still stream rests (udpRestUs): the leg's thread runs some 200 times a second and not 1,000. Nothing comes later for it: each TAIL,
// picture, sound packet, report, key frame request and record is where it is with a pump each millisecond, a verdict on silence too.
void resting(){
  int still=0,busy=0;
  const auto run=[&](bool rests,const std::function<void(Link&,uint64_t&)>& scenario){
    Link link;link.asLeg=link.wssFeedback=true;link.rests=rests;link.upDelayUs=12000;auto pts=onUdp(link);play(link,300,pts);scenario(link,pts);return std::pair{std::move(link.seen),std::move(link.records)};};
  const auto same=[&](const char* what,const std::function<void(Link&,uint64_t&)>& scenario){
    const auto [before,rows]=run(false,scenario);const auto [after,others]=run(true,scenario);require(before.size()>100&&rows==others,what);
    for(size_t n=0;n<before.size();++n)require(n<after.size()&&before[n]==after[n],what);require(before.size()==after.size(),what);return rows;};
  same("A rest moved something of a still stream",[&](Link& link,uint64_t& pts){
    link.step(1000);const int from=link.pumps;link.step(4000);(link.rests?still:busy)=(link.pumps-from)/4;
    for(int n=0;n<40;++n){link.step(37+n*53%190);pts+=16667;route(link,video(pts,false,n%5?900:60000));}
    for(int n=0;n<80;++n){link.step(10);pts+=10000;route(link,media(2,false,pts,160));}
    link.step(700);auto info=streamInfo;link.path.outgoing(true,info);pts+=1000;require(!route(link,video(pts,true)),"The new stream's first IDR went on UDP");link.client.receiver->keyFrameOtherPath();link.armed();
    pts+=1000;require(route(link,video(pts,true)),"The path did not come back after the new stream");link.step(900);});
  require(busy>=990&&still<=230,"The leg's thread does not rest on a still screen");++passed;
  // The client's network away under a still screen, then under a picture each half second.
  const auto held=same("A rest moved something of a pause",[&](Link& link,uint64_t& pts){
    for(const int gone:{250,320,480,900,1500,3000}){link.step(777);link.away=true;link.step(gone);link.back();link.step(1300);pts+=500000;route(link,video(pts));}});
  require(std::count(held.begin(),held.end(),std::pair{udpPathHeld,uint32_t(udpPathPaused)})==3,"Fixture: the pauses were not seen");
  // UDP dead both ways, the client's network not, and the way back after 30 s; then only the reports missing.
  const auto left=same("A rest moved a verdict",[&](Link& link,uint64_t& pts){
    link.step(777);link.upCut=link.downCut=true;link.step(4000);link.upCut=link.downCut=false;require(link.stat("udpPath")==0,"Fixture: a dead path did not end");
    pts+=1000;require(!route(link,video(pts,true)),"The forced IDR went on UDP");link.client.receiver->keyFrameOtherPath();const int forced=link.keyFrames;require(link.stepUntil([&]{return link.keyFrames>forced;},31000),"UDP was not tried again");
    pts+=1000;require(route(link,video(pts,true)),"The retry's key frame stayed on WebSocket");link.step(1777);link.upCut=true;link.step(4000);});
  require(std::count(left.begin(),left.end(),std::pair{udpPathOnWss,uint32_t(udpPathSilent)})==2,"Fixture: the verdicts were not taken");++passed;
  // How late the thread is stays known: a report that lay here longer than the sleep it was given says so, and the sleep itself is no delay.
  {Link link;auto pts=onUdp(link);play(link,300,pts);link.step(600);link.upCut=true;
   // (Right behind a datagram of its own, so that no TAIL is due.)
   const auto late=[&](uint64_t us){const auto sent=link.wire;require(link.stepUntil([&]{return link.wire>sent;},250),"Fixture: no TAIL");const auto report=link.client.seal(feedbackPlain(link.client.challenge,5,uint32_t(link.stat("udpDatagrams"))+1));link.now+=us;link.path.received(report,link.now);return link.lates.back();};
   require(late(udpRestUs+udpReadLateUs)==0&&late(udpRestUs+udpReadLateUs+1000)==udpRestUs+udpReadLateUs+1000,"A still stream's late thread did not say so");
   pts+=16667;route(link,video(pts));require(late(udpReadLateUs+1000)==udpReadLateUs+1000,"Behind a picture the thread was thought to rest");++passed;}
}
// What arrived, for the rate controller: the bytes sent since the last FEEDBACK and the share of them the client counted.
void arrival(){
  Link link;auto pts=onUdp(link);link.arrived.clear();
  for(int n=0;n<60;++n){pts+=16667;route(link,video(pts,false,24000));link.step(16);}
  uint64_t sent=0,got=0;for(size_t n=2;n<link.arrived.size();++n){got+=link.arrived[n].first;sent+=link.arrived[n].second;}
  require(link.arrived.size()>=8&&sent>=1000000&&double(got)>=0.93*double(sent)&&double(got)<=1.07*double(sent),"A clean path did not report about everything sent as arrived");
  link.dropDown=[](size_t n){return n%2==0;};link.arrived.clear();
  for(int n=0;n<40;++n){pts+=16667;route(link,video(pts,false,24000));link.step(16);}
  sent=got=0;for(size_t n=2;n<link.arrived.size();++n){got+=link.arrived[n].first;sent+=link.arrived[n].second;}
  require(sent>=300000&&double(got)>=0.4*double(sent)&&double(got)<=0.6*double(sent),"Half the datagrams lost was not reported as half arrived");++passed;
}
void statistics(){
  Link link;const auto clean=textBytes(R"({"type":"stream.stats","encodedFps":60})");auto text=clean;link.path.probePassed();link.step(5);require(!link.path.outgoing(true,text)&&text==clean,"Stats changed with no key exchange");
  auto other=textBytes(R"({"type":"stream.info"})");require(!link.path.outgoing(true,other),"Text was taken");
  link.handshake();link.step(5);require(link.stat("udpPath")==0&&link.stat("udpDatagrams")>=1&&link.stat("udpRetransmits")==0&&link.stat("udpFallbacks")==0&&link.stat("udpBacklogKeys")==0&&link.stat("udpClientKeys")==0&&link.stat("udpRefused")==0,"Stats fields missing after the exchange");++passed;
}
void exhausted(){
  Link link;auto pts=onUdp(link);play(link,100,pts);const int keys=link.keyFrames;UdpMediaPathTest::nextSequence(link.path,core::sequenceLimit);link.step(2);
  require(link.hasRecord(udpPathOnWss,udpPathExhausted)&&link.keyFrames==keys+1&&!route(link,video(pts+1)),"The sequence limit left media on UDP");
  link.step(400000);require(link.keyFrames==keys+1,"A spent sequence space was retried");++passed;
}
void sessionSignals(){
  // What replaces the WebSocket queue while on UDP.
  AdaptiveBitrateSession session;std::vector<int> published;session.start("s",{true,20000000,100000000},60,[&](const std::string&,int value){published.push_back(value);});
  Sleep(200);session.queue(0,8*1024*1024,1);require(published.size()==1,"The queue guard did not act on WebSocket");Sleep(200);
  session.udpPath(true);const auto cuts=published.size();session.queue(0,8*1024*1024,1);require(published.size()==cuts,"The WebSocket queue moved a UDP stream");
  Sleep(350);  // past the guard's own 300 ms, or this report could not cut with or without the gate
  session.feedback(JsonParser::parse(R"({"type":"stream.feedback","sessionId":"s","epoch":0,"bytes":1,"intervalUs":100000,"relayQueuedBytes":99999999,"frames":[]})"));require(published.size()==cuts,"stream.feedback moved a UDP stream");
  // A clear FEEDBACK may give the WebSocket guard's cut back (a cut without a measured cause), and publish that.
  require(session.udpFeedback(1000,10,0)==session.target(),"FEEDBACK did not return the target");const auto fed=published.size();
  const auto before=session.target();session.udpBacklog();require(session.target()==before&&published.size()==fed,"A full pacer queue cut the rate of a path with room (office-rate-v1)");
  Sleep(1);session.udpFeedback(1000,10,5);session.udpBacklog();require(session.target()<before&&published.size()>fed,"The pacer backlog did not cut on a path that loses");const auto cut=published.size();Sleep(200);
  session.udpPath(false);session.queue(0,8*1024*1024,1);require(published.size()==cut+1,"The queue guard did not come back");
  session.udpPath(true);session.start("s",{true,20000000,100000000},60,[&](const std::string&,int value){published.push_back(value);});Sleep(200);const auto now=published.size();session.queue(0,8*1024*1024,1);require(published.size()==now+1,"A new stream inherited the UDP path");
  session.stop();require(session.udpFeedback(1000,1,0)==0,"A stopped session answered");++passed;
}
// path-edge-v1 (bitrate_controller.hpp, path_edge_record.hpp), one stream on UDP: it uses its target and the target
// is being raised; then the round trip rises 11 and 14 ms above its floor. One step back of 6 %, published to the
// worker, and one journal row for the Agent to write.
void sessionEdge(){
  uint64_t now=1000,pts=0;AdaptiveBitrateSession session;session.clock([&]{return now;});std::vector<int> published;
  const auto begin=[&]{session.start("s",{true,20000000,100000000},60,[&](const std::string&,int value){published.push_back(value);});session.udpPath(true);};
  const auto report=[&](uint64_t rttUs){
    for(int frame=0;frame<6;++frame){now+=16667;pts+=16667;std::vector<uint8_t> bytes(size_t(session.target())/8/60,0);bytes[0]=1;for(int i=0;i<8;++i)bytes[4+i]=uint8_t(pts>>(8*i));session.outgoing(false,bytes);}
    return session.udpFeedback(rttUs,400,0,100000,100000);};
  begin();for(int n=0;n<20;++n)report(20000);
  const int before=session.target();require(before>=30000000&&before<100000000&&!session.takeEdge(),"Edge: fixture, a rate that is being raised");
  require(report(31000)==before&&!session.takeEdge(),"Edge: one report with a standing queue moved the rate");
  const int stepped=report(34000);const auto row=session.takeEdge();
  require(stepped==session.target()&&stepped>=int(0.93*before)&&stepped<=int(0.96*before)&&published.back()==stepped,"Edge: the growing queue was not stepped back from, or the worker was not told");
  require(row&&*row==PathEdgeGate::Row{uint32_t(before)/1000,14,0}&&!session.takeEdge(),"Edge: the step back left no journal row, or left it twice");
  // A new session starts its own record: its first step gets a row though the minute is not over.
  begin();for(int n=0;n<20;++n)report(20000);report(31000);report(34000);
  require(session.takeEdge().has_value(),"Edge: a new session's first step back was held back by the session before it");
  // path-floor-v1: the way becomes 80 ms longer and stays so whatever is sent: one row, with how much longer.
  require(!session.takeFloor(),"Floor: a row without a longer way");
  const auto moving=[&](uint64_t rttUs){  // What the stream really carried in those 100 ms: it changes as the rate does.
    const auto carried=uint32_t(session.target()/80);
    for(int frame=0;frame<6;++frame){now+=16667;pts+=16667;std::vector<uint8_t> bytes(carried/6,0);bytes[0]=1;for(int i=0;i<8;++i)bytes[4+i]=uint8_t(pts>>(8*i));session.outgoing(false,bytes);}
    session.udpFeedback(rttUs,400,0,carried,carried);};
  for(int n=0;n<40;++n)moving(100000);
  const auto longer=session.takeFloor();require(longer&&longer->queueMs>=79&&longer->queueMs<=81&&longer->kbps&&!session.takeFloor(),"Floor: the longer way left no journal row, or left it twice");
  session.stop();require(!session.takeEdge()&&!session.takeFloor(),"Edge: a stopped session kept a row");++passed;
}
// office-rate-v1 (bitrate_controller.hpp, office_rate_record.hpp): a resting desktop at 8 Mbps sends a page at 24. The
// target follows what arrived, the worker is told, and the Agent gets one journal row; a narrow path's pace is told too.
void sessionOffice(){
  uint64_t now=1000000;AdaptiveBitrateSession session;session.clock([&]{return now;});std::vector<int> published;
  session.start("s",{true,8000000,100000000},60,[&](const std::string&,int value){published.push_back(value);});session.udpPath(true);
  const auto report=[&](double mbps,uint64_t rttUs=25000,uint32_t lost=0,double share=1){now+=100000;const auto sent=uint32_t(mbps*1e6/80),arrived=uint32_t(sent*share);return session.udpFeedback(rttUs,arrived/1200+1,lost,arrived,sent,0);};
  for(int n=0;n<20;++n)report(0.3);require(session.target()==8000000&&!session.takeOffice()&&!session.udpPace(),"Office: a resting desktop moved the rate or left a row");
  report(24);report(24);report(0.3);const int raised=report(0.3);
  require(raised==session.target()&&raised>=21000000&&raised<=21700000&&published.back()==raised,"Office: the page did not raise the rate, or the worker was not told");
  const auto row=session.takeOffice();require(row&&*row==OfficeRateGate::Row{uint32_t(raised)/1000,8000,0,1,0,0}&&!session.takeOffice(),"Office: the raise left no journal row, or left it twice");
  for(int n=0;n<20;++n)report(0.3);report(64,80000,0,0.3);report(64,90000,40,0.3);
  require(session.udpPace()>=24000000&&session.udpPace()<=59000000,"Office: a path that could not take the bursts set no pace");
  session.start("s",{true,8000000,100000000},60,[&](const std::string&,int value){published.push_back(value);});session.udpPath(true);
  for(int n=0;n<20;++n)report(0.3);require(!session.udpPace(),"Office: a new stream inherited the pace");report(24);report(24);report(0.3);report(0.3);require(session.takeOffice().has_value(),"Office: a new stream's first row was held back by the one before it");
  session.stop();require(!session.udpPace()&&!session.takeOffice(),"Office: a stopped session told a pace or kept a row");++passed;
}
}
// What this PC's socket refuses is counted, said in stream.stats and recorded: at once, then at most every 10 s.
void socketRefusals(){
  Link link;auto pts=onUdp(link);play(link,100,pts);link.step(20);
  require(link.stat("udpSendRefused")==0&&!link.hasRecord(udpPathRefused,0),"A refusal was counted on a socket that took everything");
  const auto rows=[&]{return std::count_if(link.records.begin(),link.records.end(),[](const auto& row){return row.first==udpPathRefused;});};
  link.socketFull=true;pts+=16667;require(route(link,video(pts,false,20000)),"The frame did not go on UDP");link.step(30);link.socketFull=false;
  const auto first=link.stat("udpSendRefused");
  require(first>=10&&rows()==1&&link.records.back().first==udpPathRefused&&link.records.back().second>=1&&link.causes.back()==10035,"The refused datagrams were not counted and recorded");
  const auto firstRowAt=link.records.size()-1;
  play(link,300,pts);require(link.client.delivered.size()>0&&link.paths.back(),"The stream did not go on after the socket took datagrams again");
  link.socketFull=true;pts+=16667;route(link,video(pts,false,20000));link.step(30);link.socketFull=false;play(link,2000,pts);
  require(link.stat("udpSendRefused")>first&&rows()==1&&link.records[firstRowAt].first==udpPathRefused,"A second row came within 10 s");
  const auto firstRow=link.records[firstRowAt].second;play(link,9000,pts);
  require(rows()==2&&link.records.back().first==udpPathRefused&&double(firstRow)+double(link.records.back().second)==link.stat("udpSendRefused"),"The later refusals were not recorded once the 10 s had passed");
  ++passed;
}
// host-held-v1: the leg's own thread did not pump for half a second while media was on UDP. One row with the gap
// and how much of it was the leg's own work; none on WebSocket or for a shorter gap; one every 10 s at most.
void legLate(){
  const auto rows=[](const Link& link){return std::count_if(link.records.begin(),link.records.end(),[](const auto& row){return row==std::pair{udpPathHeld,uint32_t(udpPathLegLate)};});};
  const auto cause=[](const Link& link){for(size_t k=link.records.size();k--;)if(link.records[k]==std::pair{udpPathHeld,uint32_t(udpPathLegLate)})return link.causes[k];return uint32_t(0);};
  require(udpLegLateCause(4801000,3000)==(4801u|3u<<16)&&udpLegLateCause(999,999)==0&&udpLegLateCause(70000000,90000000)==(65535u|65535u<<16),"The row's two times are not packed as written");
  {Link link;link.wssFeedback=true;auto pts=onUdp(link);play(link,300,pts);
    require(rows(link)==0,"An ordinary pace was called late");
    // 499 ms between two pumps (the step adds its own millisecond): under the limit.
    link.now+=498000;link.step();require(rows(link)==0,"A gap under half a second was recorded");
    play(link,300,pts);
    // 4.801 s between two pumps, of which the thread waited 4.798 s: 3 ms were its own work.
    link.path.waited(4798000);link.now+=4800000;link.step();
    require(rows(link)==1&&cause(link)==(4801u|3u<<16),"The leg's 4.8 s were not recorded with the part that was its own work");
    play(link,2000,pts);require(link.stat("udpPath")==1,"The stream left UDP: the next checks would prove nothing");
    // Again within 10 s: no second row.
    link.now+=600000;link.step();require(rows(link)==1,"A second row came within 10 s");
    play(link,10000,pts);require(link.stat("udpPath")==1,"The stream left UDP: the next check would prove nothing");
    // After them: a row again, of exactly the limit. No wait was told: all of it was the leg's own work, and the
    // wait told for an earlier pump is not counted again.
    link.now+=499000;link.step();require(rows(link)==2&&cause(link)==(500u|500u<<16),"A gap of exactly half a second after the 10 s was not recorded, or kept an older pump's wait");
    // A wait told longer than the gap (two readings of the clock) is no work at all, not a huge number.
    play(link,10000,pts);require(link.stat("udpPath")==1,"The stream left UDP: the next check would prove nothing");
    link.path.waited(9000000);link.now+=499000;link.step();require(rows(link)==3&&cause(link)==500u,"A wait longer than the gap was not read as no work");
    ++passed;}
  // Media on WebSocket: the leg carries nothing there, and nothing is recorded.
  {Link link;require(!route(link,video(1000,true)),"The first IDR did not stay on WebSocket");link.handshake();link.step(5);
    require(link.stat("udpPath")==0,"The stream is not on WebSocket");link.now+=4800000;link.step();require(rows(link)==0,"A gap was recorded with media on WebSocket");++passed;}
}
int main(){
  try{
    socketRefusals();legLate();
    for(const auto& scenario:{exchangeRules,proofRequired,switching,firstIdrStaysOnWss,directInputGates,staleProof,fallback,pauses,returnLate,retry,goodMinutes,legEnds,tooLarge,soundAgain,soundOverSize,stalledLeg,hostile,keyframeRequests,lossAnswers,tilesFirst,tilesKept,bitrate,resting,arrival,statistics,exhausted,sessionSignals,sessionEdge,sessionOffice})scenario();
    std::cout<<"{\"kind\":\"udp-media-path\",\"passed\":"<<passed<<",\"link\":\"simulated\",\"sockets\":false}\n";return 0;
  }catch(const std::exception& error){std::cerr<<"UDP media path check failed: "<<error.what()<<"\n";return 1;}
}
