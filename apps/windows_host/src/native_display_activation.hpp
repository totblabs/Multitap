#pragma once
#include "native_display_topology.hpp"
#include "native_activation_diagnostic.hpp"
#include <atomic>
#include <mutex>
namespace host {
inline std::string nativeDisplayLeaseKey(const Json& snapshot){
  const auto pid=snapshot.get("servicePid").number(),generation=snapshot.get("generation").number();
  const auto instance=snapshot.get("deviceInstanceId").string();
  if(!nativeDisplayInteger(pid,1,UINT32_MAX)||!nativeDisplayInteger(generation,1,UINT32_MAX)||!nativeDisplayInstanceId(instance)||snapshot.get("recoveryRequired").boolean())throw std::runtime_error("native_display_snapshot_invalid");
  std::string key=instance+":"+std::to_string(DWORD(pid))+":"+std::to_string(DWORD(generation));
  for(const auto& target:nativeDisplayTargets(snapshot))key+='/'+target.id+':'+std::to_string(target.adapter.HighPart)+':'+std::to_string(target.adapter.LowPart)+':'+std::to_string(target.target)+':'+std::to_string(target.width)+':'+std::to_string(target.height);
  return key;
}
class NativeActivationGate {
 public:
  bool begin(const std::string& key,uint64_t nowMs=GetTickCount64()){std::lock_guard lock(mutex_);if(key.empty()||key==attempted_)return false;attempted_=key;blocked_=true;running_=true;beganMs_=nowMs;return true;}
  void observed(const std::string& key,bool acknowledged,bool applied,bool verifiedReady=false){
    std::lock_guard lock(mutex_);
    if(attempted_!=key)return;
    running_=false;
    if(!acknowledged)return;
    // A fresh CCD verification can succeed without SetDisplayConfig when the
    // requested topology is already active. Retain that generation just like
    // a verified apply; otherwise each periodic probe reblocks streaming.
    if(verifiedReady){blocked_=false;return;}
    if(!applied){attempted_.clear();blocked_=false;}
  }
  bool readinessAllowed(const std::string& key)const{std::lock_guard lock(mutex_);return !key.empty()&&(attempted_!=key||!blocked_);}
  // The capability report (steady-look-v1). While an activation is under way its lease keeps the readiness it had, for as
  // long as whoever asks for the display waits for the answer (activationWaitMs). It used to be reported as not ready
  // for that moment, and the card in the app changed under the pointer: a press on it was lost (GitHub 51943656529).
  bool readinessReported(const std::string& key,uint64_t nowMs=GetTickCount64())const;
  bool rearmAfterConsole(const std::string& key){
    std::lock_guard lock(mutex_);
    // Only a known successful activation of this exact lease may be retried
    // after the console deliberately deactivated it. Preserve uncertain work.
    if(key.empty()||attempted_!=key||blocked_)return false;
    attempted_.clear();return true;
  }
  // probeDisplay: the worker verified this activation and the probe found the desktop eligible, but the probe was
  // stopped, or the session changed or locked, before the commit (activationReady), which alone moves the display
  // from starting to stable. With the key kept no later probe would activate, and the desktop would stay pending
  // until a sign-out, a Host restart or a Console hold. The next probe begins it again; its check finds the
  // topology already active. Uncertain work (blocked) is kept, as after a console.
  bool rearmUncommitted(const std::string& key){
    std::lock_guard lock(mutex_);
    if(key.empty()||attempted_!=key||blocked_)return false;
    attempted_.clear();return true;
  }
 private:mutable std::mutex mutex_;std::string attempted_;bool blocked_=false,running_=false;uint64_t beganMs_=0;
};
// activation-wait-v1: what the service's own look at the display is doing. After the outputs changed, that look is an
// activation: the new lease counts as not ready from its beginning to its end (NativeActivationGate), about a second.
// A stream asked for in that second used to end it and was refused, and the ended activation was then a recovery that
// took ten to twenty seconds (GitHub 51832904767, 51906239397: the first connection after two monitors became one).
// Whoever wants the display therefore waits for it first; a look that only reads is ended at once as before.
enum class DisplayLook : uint8_t { none, beginning, reading, activating };
inline constexpr uint32_t activationWaitMs = 5000;
inline bool NativeActivationGate::readinessReported(const std::string& key,uint64_t nowMs)const{
  std::lock_guard lock(mutex_);
  return !key.empty()&&(attempted_!=key||!blocked_||(running_&&nowMs-beganMs_<activationWaitMs));
}
template<class Look,class Nap> bool activationSettled(Look&& look,Nap&& nap,uint32_t& waitedMs,uint32_t limitMs=activationWaitMs){
  constexpr uint32_t step=10;
  for(waitedMs=0;;waitedMs+=step){
    const DisplayLook now=look();if(now!=DisplayLook::beginning&&now!=DisplayLook::activating)return true;
    if(waitedMs>=limitMs)return false;nap(step);
  }
}
// The service's one look at the display: what it is doing, and whether it is to end early. What the look was to find
// out can grow old under it (a stream's end, a change of the count: invalidateDisplay). A look that only reads is then
// ended at once, a new one follows. An activation is never ended for that: its worker is switching the outputs, and an
// ended one is a recovery, seconds in which the desktop takes nobody. Until Host 1.1.106 a count change ended it just
// before it began to wait for it (GitHub 51948369056: waited 40 ms, refused, 1.1 s of recovery). Its answer is still not
// kept for the report (DisplayReadinessCache's ticket is old), only the outputs it verified are. A look that still waits for
// its desktop (worker_desktop_wait.hpp) is decided twice: as one that reads while it waits, then as what it is.
class DisplayProbeLook {
 public:
  void begin(){std::lock_guard lock(mutex_);look_=DisplayLook::beginning;stale_=false;stopped_=false;}
  void decided(bool activation){std::lock_guard lock(mutex_);look_=activation?DisplayLook::activating:DisplayLook::reading;if(stale_&&!activation)stopped_=true;}
  void ended(){std::lock_guard lock(mutex_);look_=DisplayLook::none;}
  void outdated(){std::lock_guard lock(mutex_);stale_=true;if(look_==DisplayLook::reading)stopped_=true;}
  void stop(){std::lock_guard lock(mutex_);stopped_=true;}
  // For whoever wants the display: ends the look unless it switches the outputs, or may be about to (false: wait for it, activationSettled).
  bool stopIdle(){std::lock_guard lock(mutex_);if(look_==DisplayLook::beginning||look_==DisplayLook::activating)return false;stopped_=true;return true;}
  DisplayLook now()const{std::lock_guard lock(mutex_);return look_;}
  const std::atomic<bool>& stopped()const{return stopped_;}
 private:mutable std::mutex mutex_;DisplayLook look_=DisplayLook::none;bool stale_=false;std::atomic<bool> stopped_{false};
};
inline bool nativeActivationPublished(const Json& snapshot){
  for(const auto* field:{"activationVerified","configurationPending","recoveryRequired"})if(!std::holds_alternative<bool>(snapshot.get(field).value))return false;
  if(!snapshot.get("activationVerified").boolean()||snapshot.get("configurationPending").boolean()||snapshot.get("recoveryRequired").boolean())return false;
  try{return !nativeDisplayLeaseKey(snapshot).empty();}catch(...){return false;}
}
// The service's capability report and a publication whose tick is old (ServiceBridge::capabilities): the tick is
// accepted fresh, or old while the service relays a stream's video. Every other reader keeps the tick's limit.
inline bool nativeLeaseReadingAccepted(bool fresh,bool videoRelayed){return fresh||videoRelayed;}
// The key includes the Windows session, service, generation and all targets.
inline std::string nativeIdleLeaseKey(const Json& snapshot,DWORD session,const NativeActivationGate& gate){
  if(!nativeActivationPublished(snapshot))return {};
  auto key=std::to_string(session)+":"+nativeDisplayLeaseKey(snapshot);
  return gate.readinessAllowed(key)?key:std::string{};
}
// A stalled service loop can make an otherwise verified idle display pending
// for a whole broker heartbeat. Check again after the publisher has run. The
// result asks the agent for a normal report. It never grants readiness.
class NativeLeaseRecheck {
 public:
  void request(std::string key) {
    std::lock_guard lock(mutex_);
    // Repeated stale heartbeats must not renew the two-read budget.
    if(key_==key)return;
    ++revision_;
    key_=std::move(key);
    // The agent may have read the old tick *after* tick() on this very
    // pass. Allow the next pass too, without waking or blocking the loop.
    remaining_=key_.empty()?0:2;
  }
  // nullopt = still stale, empty = invalid, otherwise the exact session and lease.
  template<class Read> bool due(Read&& read) {
    uint64_t revision;
    {
      std::lock_guard lock(mutex_);
      if(!remaining_)return false;
      revision=revision_;
      --remaining_;
    }
    // File and service queries must not run under the request lock.
    const auto fresh=read();
    if(!fresh)return false;
    std::lock_guard lock(mutex_);
    // Cancellation and re-registration may have installed the same key.
    if(revision_!=revision)return false;
    const bool matches=*fresh==key_;
    ++revision_;
    key_.clear();remaining_=0;
    return matches;
  }
 private:
  std::mutex mutex_;
  std::string key_;
  uint64_t revision_=0;
  unsigned remaining_=0;
};

struct NativeBootstrapAccess {
  std::function<bool()> selected,eligible;
  std::function<DisplayState()> probe;
  std::function<Json()> snapshot;
  std::function<NativeTopologyResult(std::span<const NativeDisplayTarget>,const std::string&)> activate;
  // Display manager v2 at rest: with another display on, the owned outputs are
  // put (or left) off instead of switched on (planDisplayV2Rest); nullopt when
  // nothing else is on, then `activate` as before. Unset: always `activate`.
  std::function<std::optional<NativeTopologyResult>(std::span<const NativeDisplayTarget>,const std::string&)> rest;
};
struct NativeBootstrapResult {DisplayState display;bool applyAttempted=false;std::optional<NativeActivationDiagnostic> diagnostic;};
inline NativeBootstrapResult bootstrapNativeDisplays(const NativeBootstrapAccess& access){
  NativeBootstrapResult result;result.display=access.probe();
  if(!access.selected()||!access.eligible()||!result.display.installed||!result.display.deviceReady||!result.display.owned||result.display.remoteSession||result.display.rebootRequired||result.display.recoveryRequired)return result;
  try{
    const auto snapshot=access.snapshot();if(snapshot.get("configurationPending").boolean())return result;
    const auto key=nativeDisplayLeaseKey(snapshot);const auto targets=nativeDisplayTargets(snapshot);
    if(!access.eligible())return result;
    // Set this before crossing the mutation boundary. A lost/throwing reply is
    // uncertainty, not permission to repeat a display transition every probe.
    result.applyAttempted=true;result.diagnostic=NativeActivationDiagnostic{"native_topology_failed",0,true,false};
    // Standby is kept only when the fresh probe shows it; anything else (a rest
    // that did not settle) falls back to switching the outputs on, as before.
    NativeTopologyResult applied;bool rested=false;
    if(access.rest)if(const auto standby=access.rest(targets,key);standby&&standby->ok&&access.eligible()&&access.probe().standby){applied=*standby;rested=true;}
    if(!rested)applied=access.activate(targets,key);
    result.applyAttempted=applied.applyAttempted;
    result.diagnostic=NativeActivationDiagnostic{applied.reason,applied.systemError,applied.applyAttempted,false};
    result.diagnostic->ccd=applied.ccdDiagnostic;
    result.display=access.probe();
    // Only this worker's fresh successful CCD verification can stage initial
    // readiness. General read-only probes keep activation pending until the
    // service durably acknowledges this exact generation.
    if(applied.ok&&access.eligible()&&(result.display.active||result.display.standby)&&result.display.error=="native_display_activation_pending"){const auto fresh=access.snapshot();if(!fresh.get("configurationPending").boolean()&&nativeDisplayLeaseKey(fresh)==key){result.display.configurationPending=false;result.display.error.clear();}}
    const bool eligible=access.eligible(),sameLease=nativeDisplayLeaseKey(access.snapshot())==key;
    if(!applied.ok||!eligible||!sameLease){
      if(applied.ok)result.diagnostic->reason=!eligible?"interactive_console_required":"native_activation_lease_changed";
      result.display.active=false;result.display.viewportProvisioning=false;result.display.monitorControlSupported=false;
      result.display.recoveryRequired=result.display.recoveryRequired||applied.recoveryRequired;
      result.display.configurationPending=true;result.display.error=applied.recoveryRequired?"native_topology_recovery_required":"native_topology_not_ready";
    }else if(result.display.streamable())result.diagnostic->windowsVerified=true;
    else result.diagnostic->reason="native_activation_observation_pending";
  }catch(const std::exception& error){
    if(!result.diagnostic)result.diagnostic=NativeActivationDiagnostic{};
    const std::string reason=error.what();result.diagnostic->reason=nativeActivationReasonKnown(reason)?reason:"native_topology_failed";
    result.diagnostic->attempted=result.applyAttempted;result.diagnostic->windowsVerified=false;
    result.display.active=false;result.display.viewportProvisioning=false;result.display.monitorControlSupported=false;result.display.configurationPending=true;result.display.recoveryRequired=result.display.recoveryRequired||result.applyAttempted;result.display.error="native_topology_not_ready";
  }catch(...){result.diagnostic=NativeActivationDiagnostic{"native_topology_failed",0,result.applyAttempted,false};result.display.active=false;result.display.viewportProvisioning=false;result.display.monitorControlSupported=false;result.display.configurationPending=true;result.display.recoveryRequired=result.display.recoveryRequired||result.applyAttempted;result.display.error="native_topology_not_ready";}
  return result;
}
}
