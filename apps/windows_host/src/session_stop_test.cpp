// Reuse the SDK's in-memory transport/production service fixture. Its original
// entry point is not executed by this target. No installed SDK/device is used.
#define main sessionStopPriorFixtureMain
#include "native_display_service_change_test.cpp"
#undef main
#include "service.hpp"
#include "wake_counter.hpp"

namespace host {
struct SessionStopTestAccess {
  static bool closedTrackTunnelStopsWorker(ServiceBridge& bridge,bool requested){
    bridge.stopped_=false;bridge.stopping_=requested;
    bridge.trackTunnelClosed();
    return bridge.stopped_;
  }
  // A track control sent while the stream's worker pipe is `pipe` (the tunnel's receiving thread).
  static void trackControl(ServiceBridge& bridge,HANDLE pipe,const std::string& id){
    bridge.id_=id;bridge.stopped_=false;bridge.stopping_=false;WorkerPipeUse::Published published(bridge.pipe_,pipe);
    bridge.trackControl("{\"type\":\"input.reset\",\"sessionId\":"+jsonQuote(id)+'}',id,true);
  }
  // A running stream whose worker's pipe is `pipe`, with the stream's own command queue or without one. One at a time:
  // what the stream's thread holds while it runs (pipe-withdrawn-v1) is kept here between the two calls.
  static inline std::unique_ptr<WorkerPipeUse::Published> published_;
  static void commandsBegin(ServiceBridge& bridge,HANDLE pipe,const std::string& id,bool queued){
    bridge.id_=id;bridge.stopped_=false;bridge.stopping_=false;bridge.streaming_=true;published_=std::make_unique<WorkerPipeUse::Published>(bridge.pipe_,pipe);if(queued)bridge.commandsBegin(pipe,false);
  }
  static void commandsEnd(ServiceBridge& bridge){bridge.commandsEnd();published_.reset();bridge.streaming_=false;bridge.stopped_=true;}
  static bool relayCommand(ServiceBridge& bridge,HANDLE pipe,const std::string& line){return bridge.workerCommand(pipe,line);}
  static bool clipboardCommand(ServiceBridge& bridge,HANDLE pipe,const std::string& line){return bridge.clipboardCommand(pipe,line);}
  static void stopping(ServiceBridge& bridge){bridge.stopping_=true;}
  // What the service's loop waits for on every pass (recoverDisplayV2).
  static void lifecycle(ServiceBridge& bridge){std::lock_guard lock(bridge.lifecycleMutex_);}
  static bool stopped(ServiceBridge& bridge){return bridge.stopped_;}
  static HANDLE relayWake(ServiceBridge& bridge){return bridge.relayWake_.value;}
  static void state(ServiceBridge& bridge,const std::string& id,bool quiescent){
    bridge.id_=id;bridge.sessionModeIsStream_=true;bridge.workerQuiescent_=quiescent;
    bridge.nativeStopGuard_=false;bridge.profileSession_=false;
  }
  static void rejected(ServiceBridge& bridge,const std::string& id){bridge.rejectedStream_=id;}
  static bool sameCurrent(ServiceBridge& bridge,const std::string& id){return bridge.id_==id;}
  static void unobservedNative(ServiceBridge& bridge){bridge.nativeStopGuard_=true;bridge.nativeStopInstance_.clear();}
  // A display manager v2 stream (single output or independent tracks) with a
  // console proof: native, profile-carrying, worker created; no reservation.
  static void v2Stream(ServiceBridge& bridge,const std::string& id,bool quiescent){
    state(bridge,id,quiescent);bridge.v2Session_=true;bridge.nativeStopGuard_=true;bridge.nativeStopInstance_="ROOT\\DISPLAY\\00a1";bridge.sessionHadProfile_=true;bridge.workerCreatedForSession_=true;
  }
  // The stream thread's actual completion for a created/dispatched worker whose
  // exit was not observed in its bounds; `process` is the retained wait handle.
  static void unexitedWorker(ServiceBridge& bridge,const std::string& id,bool v1Profile,HANDLE process){
    state(bridge,id,false);bridge.v2Session_=!v1Profile;bridge.profileSession_=v1Profile;
    bridge.completeProfileWorkerExit(false,true,true,process);
    bridge.profileSession_=false;
  }
  static bool quiescentNow(ServiceBridge& bridge){return bridge.workerQuiescentNow();}
  static void qemuUnexited(ServiceBridge& bridge,const DisplayOperationKey& key,HANDLE process){
    auto op=std::make_shared<ServiceBridge::ConsoleOperation>();op->key=key;op->qemu=true;op->finished=true;op->result={false,true,"qemu_console_unavailable"};op->unexited=WinHandle(process);
    bridge.consoleOperation_=std::move(op);bridge.consoleRunning_=true;
  }
  static void qemuModel(ServiceBridge& bridge,const DisplayOperationKey& key,bool finished,bool quiet,bool held){
    auto op=std::make_shared<ServiceBridge::ConsoleOperation>();op->key=key;op->qemu=true;op->finished=finished;op->quiet=quiet;op->result={held,held,held?"qemu_console_restored":"qemu_console_unavailable"};
    if(held){op->hold.begin(uint64_t(streamMonotonicMillis()));op->hadHold=true;}bridge.consoleOperation_=std::move(op);bridge.consoleRunning_=true;bridge.qemuAdmissionModel_=true;
  }
  static uint64_t holdDeadline(ServiceBridge& bridge){return bridge.consoleOperation_->hold.deadline();}
  static bool holding(ServiceBridge& bridge){return bridge.qemuConsoleHolding();}
  static bool expireHold(ServiceBridge& bridge){return bridge.qemuConsoleQuiescent(holdDeadline(bridge));}
  static bool probeBlocked(ServiceBridge& bridge){bridge.probeDisplay(1,true);return bridge.qemuProbeAdmissions_==0&&!bridge.probe_.joinable()&&!bridge.probing_;}
  static bool probeAdmitted(ServiceBridge& bridge){const unsigned before=bridge.qemuProbeAdmissions_;bridge.probeDisplay(1,true);return bridge.qemuProbeAdmissions_==before+1;}
  static bool consoleRestorePending(ServiceBridge& bridge){return bridge.consoleRestorePending_;}
  // boot-ready-v1: probes the loop's boot probe admits (the model starts no worker).
  static unsigned bootProbeAdmissions(ServiceBridge& bridge){bridge.qemuAdmissionModel_=true;const unsigned before=bridge.qemuProbeAdmissions_;bridge.bootProbe();return bridge.qemuProbeAdmissions_-before;}
  static void observedNotReady(ServiceBridge& bridge,DWORD session){bridge.displayCache_.complete(bridge.displayCache_.begin(session),DisplayState{},Clock::now(),false);}
  // A probe's ready result under the change signals of now (backlog #70).
  static void observedReady(ServiceBridge& bridge,DWORD session){
    DisplayState display;display.installed=display.deviceReady=display.active=display.owned=true;display.foreign=0;display.width=1920;display.height=1080;display.name=L"\\\\.\\DISPLAY2";display.monitors.push_back({"0",display.name,0,0,1920,1080,true});
    bridge.displayCache_.complete(bridge.displayCache_.begin(session,displayProbeKey()),display,Clock::now(),true);
  }
  static void completeQemuModel(ServiceBridge& bridge){auto& op=*bridge.consoleOperation_;op.finished=true;op.quiet=true;op.result={false,true,"qemu_console_cancelled"};}
  static bool streamAdmitted(ServiceBridge& bridge){return bridge.qemuStreamAdmissions_==1;}
  // capability_inputs.hpp: substituted session view and console identities; the
  // admission model keeps any display probe from starting a worker.
  static void capabilityAccess(ServiceBridge& bridge,CapabilityInputAccess access){bridge.capabilityInputs_.access_=std::move(access);bridge.capabilityInputs_.invalidate();bridge.qemuAdmissionModel_=true;}
  static uint64_t capabilityInvalidations(ServiceBridge& bridge){return bridge.capabilityInputs_.invalidations();}
  static void activeStream(ServiceBridge& bridge,DWORD session,bool active){bridge.session_=session;bridge.stopped_=!active;bridge.streaming_=active;}
  static void admissionModel(ServiceBridge& bridge){bridge.qemuAdmissionModel_=true;}
  // qemu_console_route.hpp: the Windows session a console request finds and this
  // machine's identity. Never the worker's state: that would start a real worker.
  static void consoleSession(ServiceBridge& bridge,QemuConsoleSessionFacts facts,std::string machine){
    if(qemuConsoleRoute(facts)==QemuConsoleRoute::worker)throw std::runtime_error("The park fixture must not reach a real worker");
    bridge.qemuFactsFixture_=[facts]{return facts;};bridge.qemuMachineFixture_=[machine]{return machine;};bridge.qemuAdmissionModel_=true;
  }
  static void machine(ServiceBridge& bridge,std::string machine){bridge.qemuMachineFixture_=[machine]{return machine;};}
  // display_v2_state_rpc.hpp through the bridge: the file and the Windows session view are substituted.
  static void stateFixture(ServiceBridge& bridge,std::function<DisplayV2Store()> store,std::function<bool(DWORD,bool)> session){bridge.displayV2StateStoreFixture_=std::move(store);bridge.displayV2StateSessionFixture_=std::move(session);}
  static DisplayV2Dispatch statePacket(ServiceBridge& bridge,const Json& value,bool authorized,DWORD session){return bridge.displayV2Packet(value,authorized,session);}
  // The recovery's pass (recoverDisplayV2) as far as the worker it would start; nothing of this PC's own Host is read or moved.
  static void recoveryModel(ServiceBridge& bridge){bridge.v1Migrated_=true;bridge.qemuAdmissionModel_=true;}
  static unsigned recoveries(ServiceBridge& bridge){return bridge.v2RecoveryAdmissions_;}
  static void streamRan(ServiceBridge& bridge){bridge.streamLayout_=true;}
  static void streamRecord(ServiceBridge& bridge,uint32_t stage,uint32_t error){bridge.observeStreamRecord(stage,error);}
  static void invalidateInputs(ServiceBridge& bridge){bridge.capabilityInputs_.invalidate();}
  static SessionPrinter& printer(ServiceBridge& bridge){return bridge.print_;}
  // lock-stream-v1: a stream that began at the lock screen of this session, open now. The worker was told to prepare its display.
  static void openedAtLock(ServiceBridge& bridge,DWORD session,AgentBridge::Send send){
    bridge.session_=session;bridge.send_=std::move(send);bridge.epochMedia_=bridge.streamSizesV2_=true;bridge.streamMonitor_="0";bridge.currentEpoch_=1;
    bridge.windowsLock_.begin(true,1);(void)bridge.windowsLock_.locked(2);bridge.lockDisplay_.begin(true);uint64_t waited=0;
    if(!bridge.lockDisplay_.ready(true,true,3,waited)||bridge.lockDisplay_.leave()!=true)throw std::runtime_error("The worker was not told to prepare the display");
    (void)bridge.windowsLock_.unlocked(4);bridge.windowsLock_.leaving();
  }
  // The same answer from before the client may ask for it again.
  static void failedLongAgo(ServiceBridge& bridge){(void)bridge.lockDisplay_.answered(false,false,GetTickCount64()-lockstream::LockedDisplay::retryMs);bridge.windowsLock_.returned(false);(void)bridge.windowsLock_.video(5);}
  static void lockStep(ServiceBridge& bridge,bool locked){bridge.lockStep(locked);}
  static std::string lockState(ServiceBridge& bridge){
    using State=lockstream::LockedDisplay::State;const auto state=bridge.lockDisplay_.state();const int next=bridge.pendingLock_;
    return std::string(state==State::none?"none":state==State::waits?"waits":state==State::preparing?"preparing":"asItIs")+(next==ServiceBridge::lockLeave?" leave":next==ServiceBridge::lockEnter?" enter":"")+
      (bridge.windowsLock_.held()?" held":"")+(bridge.v2Rpc_?" rpc":"")+(bridge.resizeDeadline_>streamMonotonicMillis()?" until":"")+(bridge.pendingResize_?" size":"");
  }
  // Its answer, and the first picture of the desktop after it.
  static void preparedAfterLock(ServiceBridge& bridge,const Json& answer){if(!bridge.lockWord(answer))throw std::runtime_error("The worker's answer was not taken");(void)bridge.windowsLock_.video(5);}
};
// A printer the client has asked for whose making waits for `user` (the first thing it asks). No channel, printer or spooler of this PC.
struct PrintEndOrderTestAccess {
  static void begin(SessionPrinter& bridge,const std::string& id,std::function<std::optional<std::wstring>(DWORD)> user){
    PrintRedirection::Options options;options.spooler={};options.defaultPrinter={};options.userSid=std::move(user);
    bridge.begin([id,options](PrintRedirection& printer){
      printer.sessionId_=id;printer.options_=options;printer.stopped_=false;printer.controller_=std::thread([&printer]{printer.run();});
      printer.receive("{\"type\":\"print.ready\",\"sessionId\":"+jsonQuote(id)+",\"protocol\":\"print-v1\",\"limits\":{\"chunkBytes\":1024,\"windowChunks\":2,\"maxJobBytes\":1048576}}");
    });
  }
};
}
namespace {
using namespace host;
int stopChecks=0;
void stopCheck(bool value,const char* reason){++stopChecks;if(!value)throw std::runtime_error(reason);}
const std::string stopSessionId="00000000-0000-0000-0000-000000000001",stopRequestId="00000000-0000-0000-0000-000000000002",otherId="00000000-0000-0000-0000-000000000003";
Json stopCommand(bool status=false){return JsonParser::parse("{\"type\":"+jsonQuote(status?"host.session.stop.status":"session.stop")+",\"sessionId\":"+jsonQuote(stopSessionId)+",\"sessionStopProtocol\":\"stop-v1\",\"stopRequestId\":"+jsonQuote(stopRequestId)+(status?"":",\"reason\":\"client_stopped\"")+'}');}
struct StopBridge final:AgentBridge {
  int starts=0,stops=0,queries=0,qemuCommands=0;SessionStopEvidence proof{true,true,false};
  void start(const Json&,Send)override{++starts;}void control(const Json&)override{}
  void stop()override{++stops;}std::string capabilities()override{return "{\"service\":true}";}
  void displayControl(const Json&,Send)override{}
  void qemuConsoleControl(const Json&,Send)override{++qemuCommands;}
  SessionStopEvidence stopSession(const std::string&)override{++stops;return proof;}
  SessionStopEvidence stoppedSession(const std::string&)override{++queries;return proof;}
};
void protocolCases(){
  for(const bool status:{false,true}){
    const auto original=stopCommand(status);stopCheck(parseSessionStopRequest(original).has_value(),"Valid stop correlation rejected");
    for(int fault=0;fault<9;++fault){auto changed=original;auto& fields=std::get<Json::Object>(changed.value);
      switch(fault){case 0:fields.erase("stopRequestId");break;case 1:streamField(changed,"stopRequestId",std::string("bad"));break;case 2:streamField(changed,"sessionId",otherId+'x');break;case 3:streamField(changed,"sessionStopProtocol",std::string("future"));break;case 4:streamField(changed,"extra",1);break;case 5:streamField(changed,"type",std::string("session.start"));break;case 6:fields["sessionId"].value=true;break;case 7:fields["stopRequestId"].value=true;break;case 8:if(status)streamField(changed,"reason",std::string("client_stopped"));else fields["reason"].value=false;break;}
      stopCheck(!parseSessionStopRequest(changed),"Malformed stop reached lifecycle mutation");
    }
  }
  SessionStopBinding binding;const auto stop=*parseSessionStopRequest(stopCommand()),query=*parseSessionStopRequest(stopCommand(true));
  stopCheck(!binding.retire(stop,otherId)&&!binding.query(query),"Foreign session bound retirement");
  stopCheck(binding.retire(stop,stopSessionId)&&binding.query(query),"Exact retirement/query failed");
  auto stale=query;stale.request=otherId;stopCheck(!binding.query(stale),"Stale query nonce accepted");
  const auto reply=JsonParser::parse(sessionStopPacket(stop,{false,true,true}));
  stopCheck(!reply.get("workerQuiescent").boolean()&&!reply.get("profileRestored").boolean(),"Unverified process exit became restored ACK");
}
void agentCases(){
  StopBridge bridge;std::vector<Json> packets;
  Agent agent([](const std::wstring&){},&bridge,[&](bool text,std::vector<uint8_t> bytes){if(text)packets.push_back(JsonParser::parse(std::string(bytes.begin(),bytes.end())));});
  const auto start=[&](const std::string& id,const std::string& mode){agent.localControl("{\"type\":\"session.start\",\"sessionId\":"+jsonQuote(id)+",\"mode\":"+jsonQuote(mode)+'}');};
  start(stopSessionId,"stream");const int stopped=bridge.stops;
  auto wrong=stopCommand();streamField(wrong,"sessionId",otherId);agent.localControl(jsonObject(wrong));
  stopCheck(bridge.stops==stopped&&packets.empty(),"Foreign stop terminated current capture");
  agent.localControl(jsonObject(stopCommand()));stopCheck(bridge.stops==stopped+1,"Exact stop did not stop bridge once");
  stopCheck(packets.size()==2&&packets.front().get("type").string()=="host.session.stopped"&&!packets.front().get("profileRestored").boolean(),"Cleanup result lost or fabricated");
  bridge.proof.profileRestored=true;agent.localControl(jsonObject(stopCommand(true)));
  stopCheck(bridge.queries==1&&packets[2].get("profileRestored").boolean()&&packets[3].get("type").string()=="host.capabilities","Status completion omitted ordered fresh capabilities");
  start(otherId,"stream");const int laterStops=bridge.stops;
  agent.localControl(jsonObject(stopCommand()));stopCheck(bridge.stops==laterStops,"Late stop of the earlier session terminated the later one");
  agent.localControl(jsonObject(stopCommand(true)));stopCheck(bridge.stops==laterStops&&bridge.queries==2,"Old cleanup status mutated the later session");
  for(const auto* type:{"host.qemu-console.prepare","host.qemu-console.cancel","host.qemu-console.status","host.qemu-console.renew"})agent.localControl("{\"type\":"+jsonQuote(type)+'}');
  stopCheck(bridge.qemuCommands==4,"QEMU preparation/status/cancel/renew did not reach service bridge");
}
void serviceCases(){
  ServiceBridge service(Credentials{});
  stopCheck(!SessionStopTestAccess::closedTrackTunnelStopsWorker(service,true),"A track socket closing during stop cancelled the worker's restore");
  stopCheck(SessionStopTestAccess::closedTrackTunnelStopsWorker(service,false),"A track socket closing unexpectedly left the worker running");
  // A track control the worker's pipe refuses (its worker ended). The relay's end decides what the broker hears
  // (worker_session_end.hpp): this write wakes it and marks nothing stopped. It used to set the stream stopped
  // and drop the track socket, so the relay's end told the broker nothing and the broker held the dropped
  // socket as a network loss (30 s) before ending with the wrong reason.
  {ServiceBridge bridge(Credentials{});
    const auto pipePair=[](const wchar_t* name,WinHandle& server,WinHandle& client){
      server=WinHandle(CreateNamedPipeW(name,PIPE_ACCESS_DUPLEX|FILE_FLAG_OVERLAPPED,PIPE_TYPE_BYTE|PIPE_READMODE_BYTE|PIPE_WAIT,1,65536,65536,0,nullptr));
      if(server.value==INVALID_HANDLE_VALUE)server.value=nullptr;
      client=WinHandle(CreateFileW(name,GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,FILE_FLAG_OVERLAPPED,nullptr));
      if(client.value==INVALID_HANDLE_VALUE)client.value=nullptr;
      return server.value&&client.value;};
    const std::wstring base=L"\\\\.\\pipe\\multitap-track-control-"+std::to_wstring(GetCurrentProcessId());
    WinHandle ended,endedPeer,later,laterPeer;
    stopCheck(pipePair((base+L"-ended").c_str(),ended,endedPeer)&&pipePair((base+L"-later").c_str(),later,laterPeer),"Own track control pipes unavailable");
    endedPeer=WinHandle();
    stopCheck(WaitForSingleObject(SessionStopTestAccess::relayWake(bridge),0)==WAIT_TIMEOUT,"The relay's wake was set before any track control");
    SessionStopTestAccess::trackControl(bridge,ended.value,stopSessionId);
    stopCheck(!SessionStopTestAccess::stopped(bridge),"A refused track control marked the stream stopped: the relay's end would tell the broker nothing");
    stopCheck(WaitForSingleObject(SessionStopTestAccess::relayWake(bridge),0)==WAIT_OBJECT_0,"A refused track control left the relay waiting for its next packet");
    SessionStopTestAccess::trackControl(bridge,later.value,stopSessionId);DWORD queued=0;
    stopCheck(PeekNamedPipe(laterPeer.value,nullptr,0,nullptr,&queued,nullptr)&&queued==0,"A track control after a refused one was written to the ended worker's pipe");
  }
  SessionStopTestAccess::state(service,stopSessionId,false);
  stopCheck(!service.stopSession(stopSessionId).workerQuiescent,"Nonjoinable thread was mistaken for verified worker-process exit");
  SessionStopTestAccess::state(service,stopSessionId,true);
  const auto clean=service.stopSession(stopSessionId);
  stopCheck(clean.workerQuiescent&&clean.profileRestored&&!clean.profileRequired,"Proved legacy worker retirement rejected");
  stopCheck(!service.stoppedSession(otherId).workerQuiescent,"Different session inherited retirement proof");
  SessionStopTestAccess::state(service,otherId,false);SessionStopTestAccess::rejected(service,stopSessionId);
  stopCheck(!service.stopSession(stopSessionId).workerQuiescent&&SessionStopTestAccess::sameCurrent(service,otherId),"Rejected request hid an older unverified process or stopped its owner");
  SessionStopTestAccess::state(service,otherId,true);
  const auto rejected=service.stopSession(stopSessionId);
  stopCheck(rejected.workerQuiescent&&rejected.profileRestored&&SessionStopTestAccess::sameCurrent(service,otherId),"Unstarted rejection stranded its reservation");
  // refused-stop-v1: a refused start that named the session this service had started does not hide that session.
  {ServiceBridge started(Credentials{});SessionStopTestAccess::v2Stream(started,stopSessionId,true);SessionStopTestAccess::rejected(started,stopSessionId);
    stopCheck(started.stopSession(stopSessionId).profileRequired&&started.stoppedSession(stopSessionId).profileRequired,"A refused repeat of a start hid the session this service had started");}
  // boot-ready-v1: a readiness change wakes the service loop at once (it used to
  // wait for the loop's next one-second pass before announcing capabilities).
  {ServiceBridge woken(Credentials{});WinHandle wake(CreateEventW(nullptr,FALSE,FALSE,nullptr));stopCheck(wake.value!=nullptr,"Own wake event unavailable");woken.readinessWake(wake.value);
    stopCheck(WaitForSingleObject(wake.value,0)==WAIT_TIMEOUT,"Registering the wake event woke the loop");
    woken.maintenanceChanged();stopCheck(WaitForSingleObject(wake.value,0)==WAIT_OBJECT_0&&woken.readinessChanged(),"A readiness change waited for the next service loop pass");}
  // boot-ready-v1: the loop's boot probe reads the live session and keeps the
  // existing probe gates, including the cache's 5 s re-probe interval.
  {ServiceBridge booting(Credentials{});const DWORD session=interactiveSession();const bool unlocked=sessionUnlocked(session);
    stopCheck(SessionStopTestAccess::bootProbeAdmissions(booting)==(unlocked?1u:0u),"The boot probe skipped the live session or its probe gates");
    SessionStopTestAccess::observedNotReady(booting,session);stopCheck(SessionStopTestAccess::bootProbeAdmissions(booting)==0,"The boot probe re-probed a fresh observation before it was due");}
  // backlog #70: a ready observation keeps the probe (a worker process) away
  // until a display or session change signal; each one makes it due at once.
  {ServiceBridge kept(Credentials{});const DWORD session=interactiveSession();
    if(sessionUnlocked(session)){
      SessionStopTestAccess::observedReady(kept,session);stopCheck(SessionStopTestAccess::bootProbeAdmissions(kept)==0,"A kept ready observation was probed again");
      noteHostDisplayChange();stopCheck(SessionStopTestAccess::bootProbeAdmissions(kept)==1,"A display change did not make the probe due");
      SessionStopTestAccess::observedReady(kept,session);noteHostSessionChange();stopCheck(SessionStopTestAccess::bootProbeAdmissions(kept)==1,"A session change did not make the probe due");
    }}
  ServiceBridge unstarted(Credentials{});SessionStopTestAccess::state(unstarted,stopSessionId,true);SessionStopTestAccess::unobservedNative(unstarted);
  stopCheck(unstarted.stopSession(stopSessionId).profileRestored,"Unobserved native device fabricated a mutation for an unstarted worker");
  // v2 (tracks too): the worker's own stop restored the state file; a failed
  // restore belongs to automatic recovery, so the broker's barrier follows
  // only the verified worker exit. No v1 profile reservation is consulted.
  for(const bool quiescent:{false,true}){
    ServiceBridge v2(Credentials{});SessionStopTestAccess::v2Stream(v2,stopSessionId,quiescent);
    const auto evidence=v2.stopSession(stopSessionId);
    stopCheck(evidence.workerQuiescent==quiescent&&evidence.profileRequired&&evidence.profileRestored==quiescent,"v2 stream stop evidence does not follow the verified worker exit");
    const auto later=v2.stoppedSession(stopSessionId);stopCheck(later.workerQuiescent==quiescent&&later.profileRestored==quiescent,"v2 stop status differs from the stop evidence");
    stopCheck(!v2.stoppedSession(otherId).workerQuiescent,"Another session inherited v2 stop evidence");
  }
}
// worker-commands-v1: the stream's worker takes no command for 2.5 s while its client sends input (field 2026-12-19,
// after a window was made larger: 2.8 s without a picture, and 6.2 s in which the service's loop stood still). The
// relay's own command and the session's lock must be had meanwhile, and every input must still arrive, in order.
void busyWorkerCases(){
  struct Seen{int64_t relayMs=0,loopMs=0,inputMs=0;int read=0;bool ordered=true;};
  const auto run=[](bool queued){
    ServiceBridge bridge(Credentials{});Seen seen;WinHandle pipe,peer;constexpr int inputs=1500;
    const auto name=L"\\\\.\\pipe\\multitap-busy-worker-"+std::to_wstring(GetCurrentProcessId())+(queued?L"-queued":L"-direct");
    pipe=WinHandle(CreateNamedPipeW(name.c_str(),PIPE_ACCESS_DUPLEX|FILE_FLAG_OVERLAPPED,PIPE_TYPE_BYTE|PIPE_READMODE_BYTE|PIPE_WAIT,1,workerPipeOutboundBytes,workerPipeInboundBytes,0,nullptr));
    peer=WinHandle(CreateFileW(name.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,FILE_FLAG_OVERLAPPED,nullptr));
    stopCheck(pipe.value!=INVALID_HANDLE_VALUE&&peer.value!=INVALID_HANDLE_VALUE,"Own busy worker pipe unavailable");
    SessionStopTestAccess::commandsBegin(bridge,pipe.value,stopSessionId,queued);
    const auto since=[](auto began){return int64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-began).count());};
    const auto timed=[&](int64_t& longest,auto&& body){const auto began=std::chrono::steady_clock::now();body();longest=std::max(longest,since(began));};
    const auto began=std::chrono::steady_clock::now();
    std::thread hands([&]{const std::string pad(200,'x');for(int n=0;n<inputs;++n){const auto message=JsonParser::parse("{\"type\":\"input\",\"sessionId\":"+jsonQuote(stopSessionId)+",\"n\":"+std::to_string(n)+",\"pad\":\""+pad+"\"}");timed(seen.inputMs,[&]{bridge.control(message);});}});
    std::thread worker([&]{Sleep(2500);int last=-1;std::atomic<bool> never{false};bool text=false;std::vector<uint8_t> bytes;
      while(seen.read<inputs&&readPipePacket(peer.value,text,bytes,never,std::chrono::seconds(3))){const auto value=JsonParser::parse(std::string(bytes.begin(),bytes.end()));if(value.get("type").string()!="input")continue;++seen.read;const int n=int(value.get("n").number(-1));if(n!=last+1)seen.ordered=false;last=n;}});
    std::thread loop([&]{while(since(began)<2500){timed(seen.loopMs,[&]{SessionStopTestAccess::lifecycle(bridge);});Sleep(5);}});
    bool refused=false;while(since(began)<2500){timed(seen.relayMs,[&]{refused|=!SessionStopTestAccess::relayCommand(bridge,pipe.value,"{\"type\":\"stream.bitrate\"}");});Sleep(5);}
    hands.join();worker.join();loop.join();SessionStopTestAccess::commandsEnd(bridge);
    stopCheck(!refused&&seen.read==inputs&&seen.ordered,"A busy worker lost input, or got it in another order");return seen;
  };
  const auto before=run(false),now=run(true);
  std::cout<<"busy worker, longest waits in ms (relay, service loop, input): "<<before.relayMs<<' '<<before.loopMs<<' '<<before.inputMs<<" without the queue, "<<now.relayMs<<' '<<now.loopMs<<' '<<now.inputMs<<" with it\n";
  stopCheck(before.relayMs>=1000&&before.inputMs>=1000,"Without the queue nothing waited: this does not see the fault");
  stopCheck(now.relayMs<300&&now.loopMs<300&&now.inputMs<300,"A busy worker still holds the relay, the service's loop or the input");
}
// The session's stop joins the clipboard's thread under the session's lock, and that thread always has one more packet
// for the worker. Neither may wait for a worker that takes nothing, and nothing is written past the queue's end.
void busyWorkerClipboardCases(){
  ServiceBridge bridge(Credentials{});
  const auto name=L"\\\\.\\pipe\\multitap-busy-clipboard-"+std::to_wstring(GetCurrentProcessId());
  WinHandle pipe(CreateNamedPipeW(name.c_str(),PIPE_ACCESS_DUPLEX|FILE_FLAG_OVERLAPPED,PIPE_TYPE_BYTE|PIPE_READMODE_BYTE|PIPE_WAIT,1,workerPipeOutboundBytes,workerPipeInboundBytes,0,nullptr));
  WinHandle peer(CreateFileW(name.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,FILE_FLAG_OVERLAPPED,nullptr));
  stopCheck(pipe.value!=INVALID_HANDLE_VALUE&&peer.value!=INVALID_HANDLE_VALUE,"Own busy clipboard pipe unavailable");
  SessionStopTestAccess::commandsBegin(bridge,pipe.value,stopSessionId,true);
  const std::string piece(60000,'y');std::atomic<int> put{0};
  std::thread clipboard([&]{for(int n=0;n<6;++n)if(SessionStopTestAccess::clipboardCommand(bridge,pipe.value,piece))++put;});
  Sleep(400);stopCheck(put<=3,"The clipboard's pieces did not wait for a busy worker");
  const auto since=[](auto began){return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-began).count();};
  auto began=std::chrono::steady_clock::now();SessionStopTestAccess::stopping(bridge);clipboard.join();
  stopCheck(since(began)<400&&put==6,"The session's stop waited for the clipboard and its busy worker");
  began=std::chrono::steady_clock::now();SessionStopTestAccess::commandsEnd(bridge);stopCheck(since(began)<400,"The end of the commands waited for a busy worker");
  DWORD before=0,after=0;stopCheck(PeekNamedPipe(peer.value,nullptr,0,nullptr,&before,nullptr)!=FALSE,"The test pipe cannot be read");
  stopCheck(!SessionStopTestAccess::relayCommand(bridge,pipe.value,"{}")&&!SessionStopTestAccess::clipboardCommand(bridge,pipe.value,"{}"),"A command was taken after the end of the queue");
  stopCheck(PeekNamedPipe(peer.value,nullptr,0,nullptr,&after,nullptr)!=FALSE&&before==after,"Something was written behind what may be half a command");
}
// lock-stream-v1: after an unlock whose display could not be prepared, the stream shows the desktop as it is. A size that the client asks for
// then is answered at once, since the client shows no picture until it is, and has the worker try that display again.
void failedLockDisplayCases(){
  const DWORD session=interactiveSession();
  if(!sessionUnlocked(session)||!sameInteractiveConsole(session)){std::cout<<"A size after an unlock without a display needs an unlocked console session; not reached here\n";return;}
  enum class Display{pending,ready,failed,failedLongAgo};struct Seen{std::string told,said,state;};
  const auto answer=[](bool ok){DisplayState display;display.viewportProvisioning=ok;return JsonParser::parse("{\"type\":\"worker.lock.result\",\"sessionId\":"+jsonQuote(stopSessionId)+",\"ok\":"+(ok?"true":"false")+",\"waits\":false,\"nativeStage\":4,\"nativeError\":31,\"foreignCount\":0,\"desktopAvailable\":true,\"display\":"+workerDisplayJson(display)+'}');};
  const auto asked=[&](Display display,std::function<void(ServiceBridge&)> after={}){
    ServiceBridge bridge(Credentials{});Seen seen;
    const auto name=L"\\\\.\\pipe\\multitap-lock-display-"+std::to_wstring(GetCurrentProcessId());
    WinHandle pipe(CreateNamedPipeW(name.c_str(),PIPE_ACCESS_DUPLEX|FILE_FLAG_OVERLAPPED,PIPE_TYPE_BYTE|PIPE_READMODE_BYTE|PIPE_WAIT,1,workerPipeOutboundBytes,workerPipeInboundBytes,0,nullptr));
    WinHandle peer(CreateFileW(name.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,FILE_FLAG_OVERLAPPED,nullptr));
    stopCheck(pipe.value!=INVALID_HANDLE_VALUE&&peer.value!=INVALID_HANDLE_VALUE,"Own lock display pipe unavailable");
    SessionStopTestAccess::commandsBegin(bridge,pipe.value,stopSessionId,false);
    SessionStopTestAccess::openedAtLock(bridge,session,[&](bool,std::vector<uint8_t> bytes){const auto said=JsonParser::parse(std::string(bytes.begin(),bytes.end()));if(said.get("type").string()=="stream.resize.failed")seen.said+=said.get("reason").string()+(said.get("unchanged").boolean()?" unchanged;":";");if(said.get("type").string()=="stream.lock")seen.said+=said.get("state").string()+';';});
    if(display==Display::ready||display==Display::failed)SessionStopTestAccess::preparedAfterLock(bridge,answer(display==Display::ready));
    if(display==Display::failedLongAgo)SessionStopTestAccess::failedLongAgo(bridge);
    bridge.control(JsonParser::parse("{\"type\":\"stream.resize\",\"sessionId\":"+jsonQuote(stopSessionId)+",\"requestId\":\"size-1\",\"resizeId\":"+jsonQuote(stopRequestId)+",\"epoch\":2,\"width\":1920,\"height\":1080,\"fps\":60,\"monitor\":\"0\"}"));
    if(after)after(bridge);
    DWORD waiting=0;if(PeekNamedPipe(peer.value,nullptr,0,nullptr,&waiting,nullptr)&&waiting){std::atomic<bool> never{false};bool text=false;std::vector<uint8_t> bytes;if(readPipePacket(peer.value,text,bytes,never,std::chrono::seconds(3)))seen.told=JsonParser::parse(std::string(bytes.begin(),bytes.end())).get("type").string();}
    seen.state=SessionStopTestAccess::lockState(bridge);SessionStopTestAccess::commandsEnd(bridge);return seen;
  };
  const auto expect=[&](const Seen& seen,const char* told,const char* said,const char* state,const char* message){if(seen.told!=told||seen.said!=said||seen.state!=state)std::cerr<<"told \""<<seen.told<<"\", said \""<<seen.said<<"\", state \""<<seen.state<<"\"\n";stopCheck(seen.told==told&&seen.said==said&&seen.state==state,message);};
  expect(asked(Display::pending),"","desktop_unavailable unchanged;","preparing held","A size was not refused while the desktop was not in the picture yet");
  expect(asked(Display::ready),"stream.resize","","none until size","A size after an unlock did not reach the worker");
  expect(asked(Display::failed),"","desktop_unavailable unchanged;","asItIs","The size that the client asks for by itself after a failure began another one");
  expect(asked(Display::failedLongAgo),"","unlocked;desktop_unavailable unchanged;","preparing leave held rpc until","A size after an unlock without a display was not answered at once, or did not have that display tried again");
  // No size is under way then, so a lock does not end the stream, and the display is prepared after the next unlock.
  expect(asked(Display::failedLongAgo,[](ServiceBridge& bridge){SessionStopTestAccess::lockStep(bridge,true);}),"","unlocked;desktop_unavailable unchanged;locked;","waits enter held","A lock before that try began was lost");
  // Locked and opened again while the worker prepares the display, which fails: the worker is to show the lock screen next, and say from there that
  // the desktop is back. With the display taken as it is, nothing was told to it any more: black for ever.
  expect(asked(Display::pending,[&](ServiceBridge& bridge){SessionStopTestAccess::lockStep(bridge,true);SessionStopTestAccess::lockStep(bridge,false);SessionStopTestAccess::preparedAfterLock(bridge,answer(false));}),"","desktop_unavailable unchanged;locked;unlocked;","waits enter held","A lock that came and went while the display was prepared left the stream without one");
}
// The Print Spooler hangs while a stream has its printer. The stream's end tells the worker at once (it gives the
// original displays back) and lets go of the thread it came on: that one keeps the Host's channel to the Broker.
void hungPrinterCases(){
  WinHandle goesOn(CreateEventW(nullptr,TRUE,FALSE,nullptr));std::atomic<int> held{0};
  {
    ServiceBridge bridge(Credentials{});
    const auto name=L"\\\\.\\pipe\\multitap-hung-printer-"+std::to_wstring(GetCurrentProcessId());
    WinHandle pipe(CreateNamedPipeW(name.c_str(),PIPE_ACCESS_DUPLEX|FILE_FLAG_OVERLAPPED,PIPE_TYPE_BYTE|PIPE_READMODE_BYTE|PIPE_WAIT,1,workerPipeOutboundBytes,workerPipeInboundBytes,0,nullptr));
    WinHandle peer(CreateFileW(name.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,FILE_FLAG_OVERLAPPED,nullptr));
    stopCheck(goesOn.value&&pipe.value!=INVALID_HANDLE_VALUE&&peer.value!=INVALID_HANDLE_VALUE,"Own hung printer pipe unavailable");
    SessionStopTestAccess::commandsBegin(bridge,pipe.value,stopSessionId,true);
    PrintEndOrderTestAccess::begin(SessionStopTestAccess::printer(bridge),stopSessionId,[&](DWORD)->std::optional<std::wstring>{++held;WaitForSingleObject(goesOn.value,40000);--held;return std::nullopt;});
    for(int i=0;i<500&&!held;++i)Sleep(10);
    stopCheck(held==1,"The printer did not begin");
    const auto since=[](auto began){return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-began).count();};
    const auto began=std::chrono::steady_clock::now();std::thread ending([&]{bridge.stop();});
    std::atomic<bool> never{false};bool text=false;std::vector<uint8_t> bytes;const bool told=readPipePacket(peer.value,text,bytes,never,std::chrono::seconds(3));const auto toldMs=since(began);
    ending.join();const auto endMs=since(began);const bool waiting=held==1;
    SessionStopTestAccess::commandsEnd(bridge);
    stopCheck(told&&text&&JsonParser::parse(std::string(bytes.begin(),bytes.end())).get("type").string()=="session.stop"&&toldMs<2000,"The worker was not told of the end while the printer waited for its spooler");
    stopCheck(waiting&&endMs<9000,"The end of the stream waited for a spooler that hangs");
  }
  stopCheck(held==1,"The bridge that goes waited for a spooler that hangs");
  SetEvent(goesOn.value);for(int i=0;i<500&&held;++i)Sleep(10);
  Sleep(200);  // the thread that was left behind lets go of what it has
}
// An own child process standing in for a stream worker that outlived the
// 8 s + 5 s exit bounds (stuck in a driver call, a starved VM).
struct LingeringWorker {
  PROCESS_INFORMATION child{};
  LingeringWorker(){
    wchar_t executable[32768]{};const auto size=GetModuleFileNameW(nullptr,executable,32768);stopCheck(size&&size<32768,"Own QA executable path unavailable");
    std::wstring command=L"\""+std::wstring(executable)+L"\" --linger";STARTUPINFOW startup{};startup.cb=sizeof(startup);
    stopCheck(CreateProcessW(executable,command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&child)!=FALSE,"Own QA lingering child creation failed");
    CloseHandle(child.hThread);child.hThread=nullptr;
  }
  ~LingeringWorker(){if(child.hProcess){if(WaitForSingleObject(child.hProcess,0)!=WAIT_OBJECT_0){TerminateProcess(child.hProcess,1);WaitForSingleObject(child.hProcess,30000);}CloseHandle(child.hProcess);}}
  HANDLE retained()const{return retainUnexitedWorker(child.hProcess);}
  void exit(){stopCheck(TerminateProcess(child.hProcess,0)!=FALSE&&WaitForSingleObject(child.hProcess,30000)==WAIT_OBJECT_0,"Own QA lingering child did not exit");}
};
void qemuWorkerCases(){
  const DisplayOperationKey key{stopRequestId,std::string(43,'a')};
  const auto status="{\"type\":\"host.qemu-console.status\",\"protocol\":\"qemu-console-v2\","+displayOperationFields(key)+'}';
  LingeringWorker worker;ServiceBridge bridge(Credentials{});
  SessionStopTestAccess::qemuUnexited(bridge,key,worker.retained());
  stopCheck(bridge.hostUpdateSessionActive()&&!SessionStopTestAccess::quiescentNow(bridge),"Unexited QEMU worker did not block update and stream admission");
  bridge.stop();
  stopCheck(bridge.hostUpdateSessionActive(),"Disconnect hid an unexited QEMU worker from Host update gating");
  Json reply;const auto send=[&](bool text,std::vector<uint8_t> bytes){stopCheck(text,"QEMU status was not text");reply=JsonParser::parse(std::string(bytes.begin(),bytes.end()));};
  bridge.qemuConsoleControl(JsonParser::parse(status),send);
  stopCheck(!reply.get("workerQuiescent").boolean()&&!reply.get("ok").boolean(),"Pending exact worker exit became a successful QEMU status");
  worker.exit();bridge.qemuConsoleControl(JsonParser::parse(status),send);
  stopCheck(reply.get("workerQuiescent").boolean()&&!reply.get("ok").boolean()&&!bridge.hostUpdateSessionActive()&&SessionStopTestAccess::quiescentNow(bridge),"Late QEMU worker exit did not release only the quiescence gate");
}
void qemuHoldModelCases(){
  const DisplayOperationKey key{stopRequestId,std::string(43,'a')};
  const auto command=[&](const char* type,const DisplayOperationKey& identity){return JsonParser::parse("{\"type\":"+jsonQuote(type)+",\"protocol\":\"qemu-console-v2\","+displayOperationFields(identity)+'}');};
  for(const bool finished:{false,true}){
    ServiceBridge bridge(Credentials{});SessionStopTestAccess::qemuModel(bridge,key,finished,finished,finished);
    stopCheck(bridge.hostUpdateSessionActive(),"QEMU pending/held stopped blocking Host updates");
    stopCheck(SessionStopTestAccess::probeBlocked(bridge),"Idle display probe started while the QEMU operation/hold owned topology");
    Json packet;const auto send=[&](bool text,std::vector<uint8_t> bytes){stopCheck(text,"QEMU model packet was not text");packet=JsonParser::parse(std::string(bytes.begin(),bytes.end()));};
    bridge.start(JsonParser::parse("{\"type\":\"session.start\",\"mode\":\"stream\",\"sessionId\":"+jsonQuote(stopSessionId)+'}'),send);
    stopCheck(packet.get("type").string()=="stream.unavailable"&&packet.get("reason").string()=="host_maintenance","Pending or held QEMU admitted a stream before release");
    // held-end-v1: the refusal is kept for a Broker whose channel went at that moment, under its own session only.
    {AgentBridge& asked=bridge;const auto kept=asked.ownEnd(stopSessionId);stopCheck(kept&&JsonParser::parse(*kept).get("type").string()=="stream.unavailable"&&JsonParser::parse(*kept).get("sessionId").string()==stopSessionId&&JsonParser::parse(*kept).get("reason").string()=="host_maintenance"&&!asked.ownEnd(otherId),"A refused start's word was not kept for the Broker that takes the session back");}
    // refused-stop-v1: the Broker's stop of that refused session, and its later question, are answered as a session
    // that never ran here: quiet as soon as the console's own worker is. Answered as an unknown one (never quiescent),
    // the Broker held its cleanup barrier after the console had gone.
    for(const auto& stopped:{bridge.stopSession(stopSessionId),bridge.stoppedSession(stopSessionId)})
      stopCheck(stopped.workerQuiescent==finished&&!stopped.profileRequired&&stopped.profileRestored==finished,"The stop of a start refused under a QEMU console did not follow the console's worker");
    if(finished){
      const auto deadline=SessionStopTestAccess::holdDeadline(bridge);bridge.qemuConsoleControl(command("host.qemu-console.status",key),send);
      stopCheck(packet.get("ok").boolean()&&packet.get("workerQuiescent").boolean()&&SessionStopTestAccess::holding(bridge),"Finished/quiet worker lost its active display hold");
      stopCheck(SessionStopTestAccess::holdDeadline(bridge)==deadline,"A status request renewed the display hold");
      auto wrong=key;wrong.nonce=std::string(43,'b');bridge.qemuConsoleControl(command("host.qemu-console.cancel",wrong),send);
      stopCheck(SessionStopTestAccess::holding(bridge),"A stale operation nonce released a display hold");
    }
    bridge.qemuConsoleControl(command("host.qemu-console.cancel",key),send);
    stopCheck(!packet.get("ok").boolean()&&packet.get("reason").string()=="qemu_console_cancelled"&&packet.get("workerQuiescent").boolean()==finished,"Cancel fabricated worker exit or lost its explicit release reason");
    if(!finished){
      stopCheck(bridge.hostUpdateSessionActive(),"Pending cancelled worker was treated as quiescent");SessionStopTestAccess::completeQemuModel(bridge);
      bridge.qemuConsoleControl(command("host.qemu-console.status",key),send);
      stopCheck(packet.get("workerQuiescent").boolean()&&packet.get("reason").string()=="qemu_console_cancelled","Exact late model completion did not provide release proof");
      {const auto later=bridge.stoppedSession(stopSessionId);stopCheck(later.workerQuiescent&&!later.profileRequired&&later.profileRestored,"The stop of the refused start stayed open after the console's worker had gone");}
    }
    stopCheck(!bridge.hostUpdateSessionActive(),"Quiet release left the Host update/idle gate latched");
    bridge.start(JsonParser::parse("{\"type\":\"session.start\",\"mode\":\"stream\",\"sessionId\":"+jsonQuote(stopSessionId)+'}'),send);
    stopCheck(SessionStopTestAccess::streamAdmitted(bridge),"Quiet console release did not reopen explicit stream preparation admission");
  }
  {ServiceBridge bridge(Credentials{});SessionStopTestAccess::qemuModel(bridge,key,true,true,true);stopCheck(SessionStopTestAccess::expireHold(bridge),"Expired hold lost its already verified worker-exit proof");Json result;
    bridge.qemuConsoleControl(command("host.qemu-console.status",key),[&](bool,std::vector<uint8_t> bytes){result=JsonParser::parse(std::string(bytes.begin(),bytes.end()));});
    stopCheck(!result.get("ok").boolean()&&result.get("workerQuiescent").boolean()&&result.get("reason").string()=="qemu_console_timeout"&&!bridge.hostUpdateSessionActive(),"Monotonic TTL did not release the hold with an honest unknown-result reason");}
  {ServiceBridge bridge(Credentials{});SessionStopTestAccess::qemuModel(bridge,key,true,true,true);bridge.stop();stopCheck(!bridge.hostUpdateSessionActive(),"Host connection shutdown retained a completed display hold");}
  // The held Console ends: its restore point (the topology from before it, foreign displays included) is the
  // v2 recovery's to restore first. The display probe, whose activation re-adds the owned outputs, waits until
  // recoverDisplayV2 has looked once, and only that long (here: no display manager v2, so the look ends at once).
  {ServiceBridge bridge(Credentials{});SessionStopTestAccess::qemuModel(bridge,key,true,true,true);
    stopCheck(!SessionStopTestAccess::consoleRestorePending(bridge),"A console restore was pending before the console ended");
    stopCheck(SessionStopTestAccess::expireHold(bridge)&&SessionStopTestAccess::consoleRestorePending(bridge)&&!bridge.hostUpdateSessionActive(),"The console's end did not hand its restore point to the v2 recovery");
    stopCheck(SessionStopTestAccess::probeBlocked(bridge),"The display probe ran before the v2 recovery looked at the console's restore point");
    bridge.recoverDisplayV2();
    stopCheck(!SessionStopTestAccess::consoleRestorePending(bridge)&&SessionStopTestAccess::probeAdmitted(bridge),"The display probe stayed held after the v2 recovery looked");}
}
void unexitedWorkerCases(){
  // v2 stream: sessions stay refused while the worker lives, and reopen (with
  // completed stop evidence) once that exact process has exited. The old code
  // judged the exit once and refused every later start until a service restart.
  {
    LingeringWorker worker;ServiceBridge bridge(Credentials{});
    SessionStopTestAccess::unexitedWorker(bridge,stopSessionId,false,worker.retained());
    const auto held=bridge.stopSession(stopSessionId);
    stopCheck(!held.workerQuiescent&&!held.profileRestored&&!SessionStopTestAccess::quiescentNow(bridge),"A live unexited worker was reported quiescent");
    std::vector<Json> replies;
    bridge.start(JsonParser::parse("{\"type\":\"session.start\",\"sessionId\":"+jsonQuote(otherId)+",\"mode\":\"stream\"}"),[&](bool text,std::vector<uint8_t> bytes){if(text)replies.push_back(JsonParser::parse(std::string(bytes.begin(),bytes.end())));});
    stopCheck(replies.size()==1&&replies[0].get("type").string()=="stream.unavailable"&&replies[0].get("reason").string()=="host_maintenance","A start was admitted beside a live previous worker");
    worker.exit();
    const auto later=bridge.stoppedSession(stopSessionId);
    stopCheck(later.workerQuiescent&&later.profileRestored&&SessionStopTestAccess::quiescentNow(bridge),"A late worker exit did not reopen sessions or complete the stop evidence");
  }
  // The exit happens before the broker's stop arrives: the stop reports it.
  {
    LingeringWorker worker;ServiceBridge bridge(Credentials{});
    SessionStopTestAccess::unexitedWorker(bridge,stopSessionId,false,worker.retained());worker.exit();
    const auto evidence=bridge.stopSession(stopSessionId);
    stopCheck(evidence.workerQuiescent&&evidence.profileRestored,"A worker that exited before the stop was reported running");
  }
  // A v1 profile stream keeps its own recovery path: no late release here.
  {
    LingeringWorker worker;ServiceBridge bridge(Credentials{});
    SessionStopTestAccess::unexitedWorker(bridge,stopSessionId,true,worker.retained());worker.exit();
    stopCheck(!SessionStopTestAccess::quiescentNow(bridge),"A v1 profile stream's unobserved exit bypassed its profile recovery");
  }
  // No retained handle (handle duplication failed): nothing is invented.
  {
    ServiceBridge bridge(Credentials{});SessionStopTestAccess::unexitedWorker(bridge,stopSessionId,false,nullptr);
    stopCheck(!SessionStopTestAccess::quiescentNow(bridge)&&!bridge.stopSession(stopSessionId).workerQuiescent,"A missing exit handle was treated as an observed exit");
  }
}
// The capability report keeps its session view and console identities
// (capability_inputs.hpp) until a change signal: two reports read them once;
// a WTS notification counted by the control handler, a display change, Host
// settings' capabilities request and a session change the loop handles each
// make the next report read again. Substituted reads report no interactive
// session, so no probe or worker starts; the rest of the report reads this
// machine's state without changing it.
void capabilityInputCases(){
  ServiceBridge bridge(Credentials{});int sessions=0,identities=0;
  CapabilityInputAccess access;access.session=[&]{++sessions;return CapabilitySessionView{};};
  access.identity=[&](DWORD){++identities;return StreamConsoleIdentity{};};access.account=[]{return std::optional<MachineFileStamp>{};};
  SessionStopTestAccess::capabilityAccess(bridge,access);
  // Identities are read only where the native provider is selected (as on a Host).
  const int perRead=nativeDisplaySelected()?1:0;
  const auto reads=[&](int expected){return sessions==expected&&identities==expected*perRead;};
  (void)bridge.capabilities();(void)bridge.capabilities();stopCheck(reads(1),"Two capability reports read the session view or console identities twice");
  noteHostSessionChange();(void)bridge.capabilities();stopCheck(reads(2),"A counted WTS session notification left the report's inputs kept");
  bridge.maintenanceChanged();(void)bridge.capabilities();stopCheck(reads(3),"A display change (invalidateDisplay) left the report's inputs kept");
  bridge.refreshDeviceObservations();(void)bridge.capabilities();stopCheck(reads(4),"Host settings' capabilities request left the report's inputs kept");
  bridge.sessionChanged({{WTS_SESSION_LOCK,0xffffffff}});(void)bridge.capabilities();stopCheck(reads(5),"A session change the loop handled left the report's inputs kept");
  // A change that leaves an active stream running still drops them, before the
  // privacy epoch rotates (it returns before invalidateDisplay). Reachable only
  // while this machine's interactive console is unlocked.
  const DWORD live=interactiveSession();
  if(live!=0xffffffff&&sessionUnlocked(live)&&sameInteractiveConsole(live)){
    SessionStopTestAccess::activeStream(bridge,live,true);const auto before=SessionStopTestAccess::capabilityInvalidations(bridge);
    bridge.sessionChanged({{WTS_SESSION_LOGON,live+1000}});const auto after=SessionStopTestAccess::capabilityInvalidations(bridge);
    SessionStopTestAccess::activeStream(bridge,0xffffffff,false);
    stopCheck(after==before+1,"A session change beside a running stream left the report's inputs kept");
  }else std::cout<<"Capability inputs: the running-stream session change case needs an unlocked console session; not reached here\n";
  // The control handler counts a session notification, and a status report
  // drops the kept SCM status, at once (before the loop runs).
  const auto sessionEpoch=hostSessionChangeEpoch().load();WTSSESSION_NOTIFICATION note{sizeof(note),1};
  (void)serviceHandler(SERVICE_CONTROL_SESSIONCHANGE,WTS_SESSION_LOCK,&note,nullptr);{std::lock_guard lock(sessionEventsMutex);sessionEvents.clear();}
  stopCheck(hostSessionChangeEpoch().load()==sessionEpoch+1,"The control handler did not count a WTS session notification");
  const auto statusEpoch=hostServiceStatusEpoch().load();reportService(SERVICE_RUNNING);
  stopCheck(hostServiceStatusEpoch().load()==statusEpoch+1,"A status report did not drop the kept SCM status");
}
// --capability-cost (measurement only): wakeups of this thread for one capability
// report with this machine's real inputs, read afresh (as every report did) and
// kept (nothing changed). Reports are 2.1 s apart, so each reads a lease snapshot
// the Host service has rewritten since, as a heartbeat does. No probe or worker
// starts. Outside the Host service the SCM status is never kept, and the v1
// recovery check reads the session list once more; both are printed to subtract.
// Refused elevated, so the stored Windows account is never decrypted here.
int capabilityCost(){
  if(elevated()){std::cerr<<"Run --capability-cost unelevated\n";return 2;}
  const auto own=[]{const auto tid=GetCurrentThreadId();for(const auto& thread:wake::sampleProcess(GetCurrentProcessId()).threads)if(thread.tid==tid)return uint64_t(thread.switches);return uint64_t(0);};
  ServiceBridge bridge(Credentials{});SessionStopTestAccess::admissionModel(bridge);(void)bridge.capabilities();
  constexpr int reports=6;uint64_t fresh=0,kept=0,scm=0,sessionList=0;
  for(int i=0;i<reports;++i){
    Sleep(2100);SessionStopTestAccess::invalidateInputs(bridge);auto before=own();(void)bridge.capabilities();fresh+=own()-before;
    Sleep(2100);before=own();(void)bridge.capabilities();kept+=own()-before;
    before=own();try{(void)queryHostServiceStatus();}catch(...){ }scm+=own()-before;
    before=own();(void)interactiveSession();sessionList+=own()-before;
  }
  const auto mean=[&](uint64_t value){return double(value)/reports;};
  const bool native=nativeDisplaySelected();
  std::cout<<"{\"kind\":\"capability-report-cost\",\"reports\":"<<reports<<",\"nativeSelected\":"<<(native?"true":"false")<<",\"inputsRead\":"<<mean(fresh)<<",\"inputsKept\":"<<mean(kept)
    <<",\"scmStatusRead\":"<<mean(scm)<<",\"scmStatusReadsPerReport\":"<<(native?3:0)<<",\"sessionListRead\":"<<mean(sessionList)<<",\"v1RecoverySessionListReads\":1}\n";
  return 0;
}
#ifdef MULTITAP_NATIVE_DISPLAY
void nativeCases(){
  for(const bool single:{false,true})for(int fault=0;fault<8;++fault){
    Fixture f(single);const auto instance=f.config.get("deviceInstanceId").string();
    const int creates=f.transport.creates,removes=f.transport.removes,releases=f.transport.releases,feeds=f.transport.feeds;
    switch(fault){case 1:f.profilePending=true;break;case 2:stopCheck(f.service->reserveStreamProfile(stopSessionId,nativeDisplayLeaseKey(f.state())),"Profile hold setup failed");break;case 3:f.transport.queryFault=1;break;case 4:f.transport.queryFault=6;break;case 5:streamField(f.config,"deviceInstanceId",std::string("ROOT\\DISPLAY\\00a2"));break;case 6:f.service->activationRecovery(uint32_t(f.state().get("generation").number()));break;case 7:streamField(f.config,"provider",std::string("untrusted"));break;}
    stopCheck(f.service->streamStopClean(instance)==(fault==0),"Fresh SDK/private profile cleanup verdict differs");
    stopCheck(!f.service->streamStopClean("ROOT\\DISPLAY\\foreign"),"Another device inherited cleanup proof");
    stopCheck(f.transport.creates==creates&&f.transport.removes==removes&&f.transport.releases==releases&&f.transport.feeds==feeds,"Cleanup query mutated SDK ownership");f.transport.checkForeign();
  }
}
// A console opened while nobody is at an unlocked administrator's console
// session (qemu_console_route.hpp), through the production bridge and SDK owner
// over the in-memory driver: signed out, locked, and a standard user signed in.
// No worker process, no Windows session and no display call is involved.
struct ParkReplies {
  std::mutex mutex;std::vector<Json> values;
  AgentBridge::Send send(){return [this](bool,std::vector<uint8_t> bytes){std::lock_guard lock(mutex);try{values.push_back(JsonParser::parse(std::string(bytes.begin(),bytes.end())));}catch(...){values.emplace_back();}};}
  Json wait(size_t count){for(int i=0;i<1000;++i){{std::lock_guard lock(mutex);if(values.size()>=count)return values[count-1];}Sleep(10);}throw std::runtime_error("A console answer did not arrive");}
  size_t count(){std::lock_guard lock(mutex);return values.size();}
};
void qemuParkCases(){
  const std::string machine="01234567-89ab-cdef-8123-456789abcdef",otherMachine="11234567-89ab-cdef-8123-456789abcdef";
  const DisplayOperationKey key{stopRequestId,std::string(43,'a')};
  const auto command=[&](const char* type,const std::string& extra={}){return JsonParser::parse("{\"type\":"+jsonQuote(type)+",\"protocol\":\"qemu-console-v2\","+displayOperationFields(key)+extra+'}');};
  const auto prepare=[&]{return command("host.qemu-console.prepare",",\"machineUuid\":"+jsonQuote(machine)+",\"model\":\"std\"");};
  const auto stream=[]{return JsonParser::parse("{\"type\":\"session.start\",\"mode\":\"stream\",\"sessionId\":"+jsonQuote(stopSessionId)+'}');};
  const QemuConsoleSessionFacts signedOut{true,false,false,false},locked{true,true,false,false},standardUser{true,true,true,false};
  const auto result=[](const Json& reply,bool ok,bool attempted,const char* reason){return reply.get("type").string()=="host.qemu-console.result"&&reply.get("ok").boolean()==ok&&reply.get("attempted").boolean()==attempted&&reply.get("workerQuiescent").boolean()&&reply.get("reason").string()==reason;};
  // Each state: the console is prepared and held, streams wait, and closing it brings the outputs back.
  for(const auto& facts:{signedOut,locked,standardUser}){
    Fixture f(true);f.service->setDisplayManagerV2(true);ServiceBridge bridge(Credentials{},nullptr,f.service.get());SessionStopTestAccess::consoleSession(bridge,facts,machine);
    ParkReplies replies;const int releases=f.transport.releases,creates=f.transport.creates;
    bridge.qemuConsoleControl(prepare(),replies.send());
    stopCheck(result(replies.wait(1),true,true,"qemu_console_restored"),"A console without an administrator's unlocked session was not prepared");
    stopCheck(f.transport.releases==releases+1&&f.service->consoleParked()&&!f.state().get("leaseActive").boolean()&&!f.state().get("recoveryRequired").boolean(),"The owned outputs stayed while the console was prepared");
    stopCheck(bridge.hostUpdateSessionActive()&&SessionStopTestAccess::holding(bridge)&&SessionStopTestAccess::probeBlocked(bridge),"A parked console did not hold the display");
    bridge.start(stream(),replies.send());
    stopCheck(replies.wait(2).get("type").string()=="stream.unavailable"&&replies.wait(2).get("reason").string()=="host_maintenance","A stream was admitted under a parked console");
    const auto deadline=SessionStopTestAccess::holdDeadline(bridge);
    bridge.qemuConsoleControl(command("host.qemu-console.status"),replies.send());
    stopCheck(result(replies.wait(3),true,true,"qemu_console_restored")&&SessionStopTestAccess::holdDeadline(bridge)==deadline,"A status request lost or renewed a parked hold");
    bridge.qemuConsoleControl(command("host.qemu-console.renew",",\"sequence\":1"),replies.send());
    stopCheck(replies.wait(4).get("type").string()=="host.qemu-console.held"&&replies.wait(4).get("sequence").number()==1&&f.service->consoleParked(),"A parked hold could not be renewed");
    for(int i=0;i<3;++i)f.service->tick();
    stopCheck(f.transport.creates==creates&&!f.state().get("leaseActive").boolean(),"The outputs came back under a held console");
    // A second console request for the same operation only repeats the answer.
    bridge.qemuConsoleControl(prepare(),replies.send());
    stopCheck(result(replies.wait(5),true,true,"qemu_console_restored")&&f.transport.releases==releases+1,"A repeated prepare parked twice");
    bridge.qemuConsoleControl(command("host.qemu-console.cancel"),replies.send());
    stopCheck(result(replies.wait(6),false,true,"qemu_console_cancelled"),"Closing a parked console did not give its release");
    stopCheck(!f.service->consoleParked()&&!bridge.hostUpdateSessionActive()&&!SessionStopTestAccess::holding(bridge),"A closed console kept the display parked");
    f.service->tick();
    stopCheck(f.transport.creates==creates+1&&f.state().get("leaseActive").boolean()&&!f.state().get("recoveryRequired").boolean(),"The outputs did not come back after the console closed");
    bridge.start(stream(),replies.send());
    stopCheck(SessionStopTestAccess::streamAdmitted(bridge),"A stream was still refused after the console closed");
    f.transport.checkForeign();
  }
  // The hold runs out (no renewal), the broker connection ends, or the machine is another: parked no longer.
  {Fixture f(true);f.service->setDisplayManagerV2(true);ServiceBridge bridge(Credentials{},nullptr,f.service.get());SessionStopTestAccess::consoleSession(bridge,signedOut,machine);ParkReplies replies;
    bridge.qemuConsoleControl(prepare(),replies.send());stopCheck(result(replies.wait(1),true,true,"qemu_console_restored"),"Fixture park failed");
    stopCheck(SessionStopTestAccess::expireHold(bridge)&&!f.service->consoleParked()&&!bridge.hostUpdateSessionActive(),"An expired hold kept the display parked");
    bridge.qemuConsoleControl(command("host.qemu-console.status"),replies.send());stopCheck(result(replies.wait(2),false,true,"qemu_console_timeout"),"An expired parked hold did not say so");}
  {Fixture f(true);f.service->setDisplayManagerV2(true);ServiceBridge bridge(Credentials{},nullptr,f.service.get());SessionStopTestAccess::consoleSession(bridge,locked,machine);ParkReplies replies;
    bridge.qemuConsoleControl(prepare(),replies.send());stopCheck(result(replies.wait(1),true,true,"qemu_console_restored"),"Fixture park failed");
    bridge.stop();stopCheck(!f.service->consoleParked()&&!bridge.hostUpdateSessionActive(),"A lost broker connection kept the display parked");}
  {Fixture f(true);f.service->setDisplayManagerV2(true);ServiceBridge bridge(Credentials{},nullptr,f.service.get());SessionStopTestAccess::consoleSession(bridge,standardUser,machine);ParkReplies replies;
    bridge.qemuConsoleControl(prepare(),replies.send());stopCheck(result(replies.wait(1),true,true,"qemu_console_restored"),"Fixture park failed");
    SessionStopTestAccess::machine(bridge,otherMachine);bridge.qemuConsoleControl(command("host.qemu-console.renew",",\"sequence\":1"),replies.send());
    stopCheck(result(replies.wait(2),false,true,"qemu_console_identity_changed")&&!f.service->consoleParked()&&!bridge.hostUpdateSessionActive(),"A hold renewed for another machine");}
  // Nothing to park, the wrong machine, or an SDK owner that refuses: nothing changes and nothing is held.
  {Fixture f(true);f.service->setDisplayManagerV2(true);ServiceBridge bridge(Credentials{},nullptr,f.service.get());SessionStopTestAccess::consoleSession(bridge,signedOut,otherMachine);ParkReplies replies;const int releases=f.transport.releases;
    bridge.qemuConsoleControl(prepare(),replies.send());
    stopCheck(result(replies.wait(1),false,false,"qemu_console_identity_changed")&&f.transport.releases==releases&&!f.service->consoleParked()&&!bridge.hostUpdateSessionActive(),"A console for another machine parked this one");}
  {Fixture f(true);f.service->setDisplayManagerV2(true);ServiceBridge bridge(Credentials{},nullptr,f.service.get());SessionStopTestAccess::consoleSession(bridge,signedOut,machine);ParkReplies replies;const int releases=f.transport.releases;
    f.service->activationRecovery(uint32_t(f.state().get("generation").number()),true);
    bridge.qemuConsoleControl(prepare(),replies.send());
    stopCheck(result(replies.wait(1),false,false,"qemu_console_unavailable")&&f.transport.releases==releases&&!f.service->consoleParked(),"A display in recovery was parked, or the refusal was not the unknown fallback");
    for(int i=0;i<200&&bridge.hostUpdateSessionActive();++i)Sleep(10);
    stopCheck(!bridge.hostUpdateSessionActive(),"A refused park left the Host busy");}
  {Fixture f(true);ServiceBridge bridge(Credentials{},nullptr,f.service.get());SessionStopTestAccess::consoleSession(bridge,QemuConsoleSessionFacts{false,false,false,false},machine);ParkReplies replies;const int releases=f.transport.releases;
    bridge.qemuConsoleControl(prepare(),replies.send());
    stopCheck(result(replies.wait(1),false,false,"qemu_console_unavailable")&&f.transport.releases==releases&&f.state().get("leaseActive").boolean()&&!bridge.hostUpdateSessionActive(),"A Host without display manager v2 did not give the old answer");}
}
// The state file requests of a worker that is not an administrator, through
// the bridge (display_v2_state_rpc.hpp): which pipe, which Windows session and
// which owned outputs the service accepts. The file is a string here.
void stateRpcBridgeCases(){
  struct File{std::optional<std::string> bytes;int saves=0,removes=0;
    DisplayV2Store store(){DisplayV2Store s;s.load=[this]{return bytes;};s.save=[this](const std::string& value){++saves;bytes=value;return true;};s.remove=[this]{++removes;bytes.reset();return true;};s.discard=[this]{bytes.reset();};return s;}};
  constexpr DWORD consoleSession=7,otherSession=8;unsigned serial=0;
  const auto nonce=[&]{char text[33]{};sprintf_s(text,"%032x",++serial);return std::string(text);};
  const auto ask=[&](ServiceBridge& bridge,DisplayV2StateRequest request,bool authorized,DWORD session){
    request.nonce=nonce();const auto reply=SessionStopTestAccess::statePacket(bridge,JsonParser::parse(displayV2StateRequestBytes(request)),authorized,session);
    stopCheck(reply.handled&&!reply.response.empty(),"A well-formed state request got no answer from the bridge");
    const auto parsed=parseDisplayV2StateReply(JsonParser::parse(reply.response),request.nonce);stopCheck(parsed.has_value(),"The bridge's state answer did not parse");return *parsed;};
  Fixture f(true);f.service->setDisplayManagerV2(true);ServiceBridge bridge(Credentials{},nullptr,f.service.get());File file;bool unlocked=true;
  SessionStopTestAccess::stateFixture(bridge,[&]{return file.store();},[&](DWORD session,bool needUnlocked){return session==consoleSession&&(!needUnlocked||unlocked);});
  // A display state naming exactly the outputs the SDK owner holds.
  NativeCcdData ccd;{auto path=WorkerFixture::path({7,0},0,9);path.flags=DISPLAYCONFIG_PATH_ACTIVE;path.sourceInfo.modeInfoIdx=0;DISPLAYCONFIG_MODE_INFO mode{};mode.infoType=DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;mode.adapterId={7,0};mode.id=0;mode.sourceMode={1600,900,DISPLAYCONFIG_PIXELFORMAT_32BPP,{0,0}};ccd.paths.push_back(path);ccd.modes.push_back(mode);}
  const auto held=nativeDisplayTargets(f.state());
  const auto state=displayV2StateBytes({"stream-x",ccd,held,std::nullopt}),digest=nativeBaselineDigest(state);
  auto foreign=held;foreign.front().target+=1;const auto foreignState=displayV2StateBytes({"stream-x",ccd,foreign,std::nullopt});
  // Not the running operation, another Windows session, or the v1 display manager: refused, nothing touched.
  stopCheck(!ask(bridge,{{},DisplayV2StateOp::load},false,consoleSession).ok,"A pipe that is not the running operation read the state");
  stopCheck(!ask(bridge,{{},DisplayV2StateOp::load},true,otherSession).ok&&!ask(bridge,{{},DisplayV2StateOp::save,{},state},true,otherSession).ok,"A worker of another Windows session was served");
  f.service->setDisplayManagerV2(false);
  stopCheck(!ask(bridge,{{},DisplayV2StateOp::save,{},state},true,consoleSession).ok,"The v1 display manager served a state request");
  f.service->setDisplayManagerV2(true);
  stopCheck(!file.bytes&&!file.saves,"A refused request stored a state");
  // The running operation's worker in the console session.
  stopCheck(ask(bridge,{{},DisplayV2StateOp::load},true,consoleSession).ok,"The running operation could not read the (absent) state");
  stopCheck(!ask(bridge,{{},DisplayV2StateOp::save,{},foreignState},true,consoleSession).ok&&!file.bytes,"A state naming outputs the SDK owner does not hold was stored");
  const auto saved=ask(bridge,{{},DisplayV2StateOp::save,{},state},true,consoleSession);
  stopCheck(saved.ok&&saved.sha256==digest&&file.bytes==state&&file.saves==1,"The running operation's state was not stored as sent");
  stopCheck(!ask(bridge,{{},DisplayV2StateOp::save,{},state},true,consoleSession).ok&&file.saves==1,"A replayed save was stored again");
  // Locked: the state can be read (to be kept), not replaced or removed.
  unlocked=false;
  const auto read=ask(bridge,{{},DisplayV2StateOp::load},true,consoleSession);
  stopCheck(read.ok&&read.sha256==digest&&read.state&&parseDisplayV2State(*read.state).session==displayV2StateForeignLabel,"A locked console session could not read the state, or read its stream label");
  stopCheck(!ask(bridge,{{},DisplayV2StateOp::remove,digest},true,consoleSession).ok&&file.bytes==state,"A locked console session removed the state");
  unlocked=true;
  stopCheck(!ask(bridge,{{},DisplayV2StateOp::remove,digest},true,otherSession).ok&&!ask(bridge,{{},DisplayV2StateOp::remove,digest},false,consoleSession).ok&&file.bytes==state,"Another session or pipe removed the state");
  stopCheck(ask(bridge,{{},DisplayV2StateOp::remove,digest},true,consoleSession).ok&&!file.bytes&&file.removes==1,"The running operation could not remove the state it restored");
  // The size request of the same pipe still goes to the SDK owner.
  const auto sized=SessionStopTestAccess::statePacket(bridge,JsonParser::parse(displayV2SizeRequestBytes({nonce(),"0",1600,900})),true,consoleSession);
  stopCheck(sized.handled&&JsonParser::parse(sized.response).get("ok").boolean()&&nativeDisplayTargets(f.state())[0].width==1600,"The size request stopped reaching the SDK owner");
  f.transport.checkForeign();
}
// lock-stream-v1: the count of the outputs is granted to the worker of a stream that was opened while Windows was locked, while it prepares
// its display after the unlock (DisplaySessionV2::startAlone), and to no other stream.
void lockedStartCountCases(){
  constexpr DWORD consoleSession=7,otherSession=8;bool unlocked=true;unsigned serial=0;
  Fixture f(true);f.service->setDisplayManagerV2(true);ServiceBridge bridge(Credentials{},nullptr,f.service.get());
  SessionStopTestAccess::stateFixture(bridge,[]{return DisplayV2Store{};},[&](DWORD session,bool needUnlocked){return session==consoleSession&&(!needUnlocked||unlocked);});
  const auto granted=[&](int count,bool authorized=true,DWORD session=7){char nonce[33]{};sprintf_s(nonce,"%032x",++serial);
    const auto reply=SessionStopTestAccess::statePacket(bridge,JsonParser::parse(displayV2CountRequestBytes({nonce,count})),authorized,session);stopCheck(reply.handled&&!reply.response.empty(),"A count request got no answer from the bridge");
    return JsonParser::parse(reply.response).get("ok").boolean();};
  const auto outputs=[&]{return nativeDisplayTargets(f.state()).size();};
  stopCheck(f.service->setOwnedCountV2(2).has_value()&&outputs()==2,"Fixture count failed");
  stopCheck(!granted(1)&&!granted(2)&&outputs()==2,"Another stream's worker changed the count");
  SessionStopTestAccess::openedAtLock(bridge,consoleSession,[](bool,std::vector<uint8_t>){});
  stopCheck(!granted(1,false)&&!granted(1,true,otherSession)&&outputs()==2,"Another pipe or Windows session changed the count");
  unlocked=false;stopCheck(!granted(1)&&outputs()==2,"The count was changed while Windows was locked");unlocked=true;
  stopCheck(granted(1)&&outputs()==1,"The one output was refused while the display was prepared");
  stopCheck(granted(2)&&outputs()==2&&granted(1)&&outputs()==1,"The count could not be put back after a failure");
  SessionStopTestAccess::failedLongAgo(bridge);stopCheck(!granted(2)&&!granted(1)&&outputs()==1,"The count was still granted after the worker's answer");
  f.transport.checkForeign();
}
// A stream that ended because Windows was locked, or because its user signed out, left its layout in force: our output alone,
// so a PC's own monitor was dark at the lock screen. The service takes the outputs away until somebody is back
// (ServiceBridge::leftLayout); then they return first and the recovery after them. The production bridge and SDK owner over the
// in-memory driver; the state file and the Windows session are substituted, and the recovery's worker is counted, not started.
struct LeftLayoutFixture {
  Fixture f{true};std::unique_ptr<ServiceBridge> bridge;std::optional<std::string> state;bool someone=true,unlocked=false;
  explicit LeftLayoutFixture(bool streamed=true){
    f.service->setDisplayManagerV2(true);bridge=std::make_unique<ServiceBridge>(Credentials{},nullptr,f.service.get());
    SessionStopTestAccess::recoveryModel(*bridge);
    SessionStopTestAccess::stateFixture(*bridge,[this]{DisplayV2Store s;s.load=[this]{return state;};return s;},[this](DWORD,bool needUnlocked){return someone&&(!needUnlocked||unlocked);});
    state=saved({7,0},9);if(streamed)SessionStopTestAccess::streamRan(*bridge);
  }
  // A saved configuration of one display: a monitor of the PC unless it is our own output.
  std::string saved(LUID adapter,UINT32 target,std::optional<DisplayV2Console> console={}){
    NativeCcdData ccd;auto path=WorkerFixture::path(adapter,0,target);path.flags=DISPLAYCONFIG_PATH_ACTIVE;path.sourceInfo.modeInfoIdx=0;
    DISPLAYCONFIG_MODE_INFO mode{};mode.infoType=DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;mode.adapterId=adapter;mode.sourceMode={1600,900,DISPLAYCONFIG_PIXELFORMAT_32BPP,{0,0}};
    ccd.paths.push_back(path);ccd.modes.push_back(mode);return displayV2StateBytes({"stream-x",ccd,nativeDisplayTargets(f.state()),console});
  }
  // One pass of the service's loop, a second after the one before it.
  void pass(int count=1){for(int i=0;i<count;++i){f.recoveryTick+=1000;f.service->tick();bridge->recoverDisplayV2();}}
  bool away(){return f.service->consoleParked()&&!f.state().get("leaseActive").boolean();}
  bool here(){return !f.service->consoleParked()&&f.state().get("leaseActive").boolean()&&!f.state().get("recoveryRequired").boolean();}
  unsigned recoveries(){return SessionStopTestAccess::recoveries(*bridge);}
};
void leftLayoutCases(){
  // What the fixture says itself, a stream's start says in the service: with a worker in the real Windows session, out of reach here.
  {std::ifstream file(MULTITAP_SERVICE_SOURCE);std::stringstream text;text<<file.rdbuf();
    stopCheck(text.str().find("v2Session_=v2;streamLayout_=streamLayout_||v2;")!=std::string::npos,"A stream no longer says that it may leave its layout behind");
    // Every place that reads a record of the stream's worker looks at it too: a monitor that came during the stream is told there.
    const auto count=[&](const char* what){size_t n=0;for(auto at=text.str().find(what);at!=std::string::npos;at=text.str().find(what,at+1))++n;return n;};
    stopCheck(count("streamPreparationObservation(value,id_)")==3&&count("observeStreamRecord(diagnostic->first,diagnostic->second)")==3,"A record of the stream's worker is read and not looked at");}
  for(const bool signedOut:{false,true}){
    LeftLayoutFixture l;l.someone=!signedOut;const int releases=l.f.transport.releases,creates=l.f.transport.creates;
    l.pass();stopCheck(l.f.transport.releases==releases+1&&l.away()&&!l.recoveries(),"The stream's layout stayed at a locked or signed-out PC: its own monitor is dark");
    // For as long as nobody is there: longer than one park lasts.
    l.pass(60);stopCheck(l.f.transport.releases==releases+1&&l.f.transport.creates==creates&&l.away()&&!l.recoveries(),"The outputs came back while nobody was there");
    // Somebody is: first the outputs, then the recovery, and no display probe before it.
    l.someone=l.unlocked=true;l.pass();
    stopCheck(!l.f.service->consoleParked()&&l.f.transport.creates==creates&&!l.recoveries()&&SessionStopTestAccess::probeBlocked(*l.bridge),"The recovery or a display probe did not wait for the outputs");
    l.pass();stopCheck(l.here()&&l.f.transport.creates==creates+1&&l.recoveries()==1&&SessionStopTestAccess::probeAdmitted(*l.bridge),"The outputs and the recovery did not follow an unlock");
    // Locked again before the recovery has restored anything: away again. Restored: they stay.
    l.unlocked=false;l.pass();stopCheck(l.away()&&l.f.transport.releases==releases+2,"A second lock left the PC's own monitor dark");
    l.unlocked=true;l.pass(2);stopCheck(l.here()&&l.recoveries()==2,"The outputs did not come back after a second lock");
    l.state.reset();l.pass();l.unlocked=false;l.state=l.saved({7,0},9);l.pass();
    stopCheck(l.here()&&l.f.transport.releases==releases+2,"A display state that no stream of this service run left took the outputs away");l.f.transport.checkForeign();
  }
  // The PC slept: the park has run out, the outputs are back for one pass.
  {LeftLayoutFixture l;l.pass();stopCheck(l.away(),"Fixture park failed");l.f.recoveryTick+=60000;l.pass();stopCheck(l.away()&&!l.recoveries(),"After a sleep the PC's own monitor stayed dark at the lock screen");}
  // The bridge goes (a new configuration): nobody would end the park.
  {LeftLayoutFixture l;l.pass();stopCheck(l.away(),"Fixture park failed");l.bridge.reset();stopCheck(!l.f.service->consoleParked(),"The outputs stayed away after the bridge had gone");}
  // Nothing is taken away: somebody is there (the recovery as ever), a state from before this service run, no display but ours, or
  // the identified Proxmox console.
  const auto stays=[](LeftLayoutFixture& l,unsigned recoveries,const char* reason){const int releases=l.f.transport.releases;l.pass(3);stopCheck(l.here()&&l.f.transport.releases==releases&&l.recoveries()==recoveries,reason);l.f.transport.checkForeign();};
  {LeftLayoutFixture l;l.unlocked=true;stays(l,3,"An unlocked PC lost the outputs, or the recovery did not run");}
  {LeftLayoutFixture l(false);stays(l,0,"A state from before this service run took the outputs away");}
  {LeftLayoutFixture l;const auto own=nativeDisplayTargets(l.f.state()).front();l.state=l.saved(own.adapter,own.target);stays(l,0,"The outputs were taken away with no other display to show the lock screen");}
  {LeftLayoutFixture l;l.state=l.saved({7,0},9,DisplayV2Console{{7,0},{7,0},0,9});stays(l,0,"A Proxmox console, which has a park of its own, lost the outputs at a lock");}
  // The PC's monitor was off when the stream began, so the state has our output alone, and somebody switched it on while the stream
  // ran: the stream's worker told so, or a restore that found the desktop locked noted it in the state.
  for(const bool told:{true,false}){LeftLayoutFixture l;const auto own=nativeDisplayTargets(l.f.state()).front();const auto alone=l.saved(own.adapter,own.target);l.state=alone;
    if(told)SessionStopTestAccess::streamRecord(*l.bridge,displayArrivedStage,1);
    else{auto noted=parseDisplayV2State(alone);noted.came=parseDisplayV2State(l.saved({7,0},9)).ccd;l.state=displayV2StateBytes(noted);}
    l.pass();stopCheck(l.away()&&!l.recoveries(),"A monitor that was switched on during a stream stayed dark at the lock screen");
    l.unlocked=true;l.pass(2);stopCheck(l.here()&&l.recoveries()==1,"The outputs and the recovery did not follow an unlock");
    // Restored: the next stream's layout, with no display but ours, is judged by itself.
    l.state.reset();l.pass();SessionStopTestAccess::streamRan(*l.bridge);l.unlocked=false;l.state=alone;stays(l,1,"A monitor of an earlier stream took the outputs away");}
  {LeftLayoutFixture l;l.state=l.saved({7,0},9,DisplayV2Console{{7,0},{7,0},0,9});SessionStopTestAccess::streamRecord(*l.bridge,displayArrivedStage,1);stays(l,0,"A display that came beside a Proxmox console took the outputs away at a lock");}
  // The outputs are busy: asked again in the next pass.
  {LeftLayoutFixture l;const std::string stream=stopSessionId;stopCheck(l.f.service->reservePreparation(stream,nativeDisplayLeaseKey(l.f.state())),"Fixture reservation failed");
    l.pass(2);stopCheck(l.f.state().get("leaseActive").boolean()&&!l.f.service->consoleParked(),"Busy outputs were taken away");
    stopCheck(l.f.service->releasePreparation(stream),"Fixture reservation was not released");l.pass();stopCheck(l.away(),"The outputs were not taken away once they were free");}
  // They could not be let go of in order: their own recovery brings them back, and nothing more is tried before somebody is there.
  {LeftLayoutFixture l;l.f.allowRecovery=true;l.f.failJournal=true;l.pass();l.f.failJournal=false;const int releases=l.f.transport.releases;
    stopCheck(!l.f.service->consoleParked(),"Outputs in recovery were called away");
    l.pass(40);stopCheck(l.here()&&l.f.transport.releases==releases&&!l.recoveries(),"Outputs that could not be let go of did not recover, or were taken away again and again");
    l.unlocked=true;l.pass();l.unlocked=false;l.pass();stopCheck(l.recoveries()==1&&l.away(),"The next lock left the PC's own monitor dark");}
  // A Console opened over the park finds the outputs gone; its end leaves them away.
  {const std::string machine="01234567-89ab-cdef-8123-456789abcdef";const DisplayOperationKey key{stopRequestId,std::string(43,'a')};
    const auto command=[&](const char* type,const std::string& extra={}){return JsonParser::parse("{\"type\":"+jsonQuote(type)+",\"protocol\":\"qemu-console-v2\","+displayOperationFields(key)+extra+'}');};
    LeftLayoutFixture l;const int releases=l.f.transport.releases,creates=l.f.transport.creates;l.pass();stopCheck(l.away(),"Fixture park failed");
    SessionStopTestAccess::consoleSession(*l.bridge,QemuConsoleSessionFacts{true,true,false,false},machine);ParkReplies replies;
    l.bridge->qemuConsoleControl(command("host.qemu-console.prepare",",\"machineUuid\":"+jsonQuote(machine)+",\"model\":\"std\""),replies.send());
    stopCheck(replies.wait(1).get("ok").boolean()&&SessionStopTestAccess::holding(*l.bridge)&&l.away(),"A console over the park was not prepared");
    l.pass(3);l.bridge->qemuConsoleControl(command("host.qemu-console.cancel"),replies.send());(void)replies.wait(2);
    l.pass(3);stopCheck(l.away()&&l.f.transport.releases==releases+1&&l.f.transport.creates==creates,"A closed console brought the outputs back to a locked PC");
    l.unlocked=true;l.pass(2);stopCheck(l.here()&&l.recoveries()==1,"The outputs did not come back after a console and an unlock");}
}
#endif
}
int main(int argc,char** argv){if(argc==2&&std::string(argv[1])=="--qemu-hold-model"){try{qemuHoldModelCases();std::cout<<stopChecks<<" QEMU service hold model checks passed; no worker/device/input operation\n";return 0;}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
 if(argc==2&&std::string(argv[1])=="--linger"){Sleep(120000);return 0;}
 if(argc==2&&std::string(argv[1])=="--capability-cost")return capabilityCost();
 try{protocolCases();agentCases();serviceCases();busyWorkerCases();busyWorkerClipboardCases();failedLockDisplayCases();hungPrinterCases();unexitedWorkerCases();qemuWorkerCases();capabilityInputCases();
#ifdef MULTITAP_NATIVE_DISPLAY
 nativeCases();qemuParkCases();stateRpcBridgeCases();lockedStartCountCases();leftLayoutCases();
#endif
 std::cout<<"{\"kind\":\"session-stop-correlation\",\"checks\":"<<stopChecks<<",\"lateWorkerExitReopensSessions\":true,\"agentBridgeAndServiceProductionMethods\":true,\"sdkAndWorkerFacts\":\"injected\",\"installedDriverContacted\":false,\"windowsDisplayChanges\":0}\n";return 0;
 }catch(const std::exception& error){std::cerr<<"Session stop: "<<error.what()<<'\n';return 1;}}
