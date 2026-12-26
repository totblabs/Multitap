#include "pending_connection.hpp"
#include <iostream>

using namespace host;
namespace {
void require(bool condition,const char* reason){if(!condition)throw std::runtime_error(reason);}
constexpr const char* requestId="d7551f4c-73dd-430a-b311-502ad036d131";
constexpr const char* hostId="a033c3ac-690a-4e1b-8557-7cd288b24ae0";
constexpr const char* desktopId="pve-149";
constexpr const char* uuid="f1769b29-ced0-40b6-981b-c0ae743ce185";
const std::string key(43,'K'),token(43,'T');
struct MemoryGuard final:ConnectionGuard{std::unique_lock<std::timed_mutex> lock;explicit MemoryGuard(std::unique_lock<std::timed_mutex> value):lock(std::move(value)){} };
ConnectionGuardPtr acquire(std::timed_mutex& mutex,DWORD wait){std::unique_lock lock(mutex,std::defer_lock);if(!lock.try_lock_for(std::chrono::milliseconds(wait)))return {};return std::make_unique<MemoryGuard>(std::move(lock));}
Json response(const std::string& status,bool creating=false,bool credentials=false){return JsonParser::parse("{\"status\":"+jsonQuote(status)+",\"expiresAt\":\"2026-10-23T00:10:00.000Z\",\"retryAfterSeconds\":3"+(creating?",\"requestId\":"+jsonQuote(requestId):"")+(credentials?",\"credentials\":{\"hostId\":"+jsonQuote(hostId)+",\"hostToken\":"+jsonQuote(token)+",\"desktopId\":"+jsonQuote(desktopId)+'}':"")+'}');}
struct Fixture {
  ConnectionAccess access;std::optional<ConnectionRequest> state;std::timed_mutex stateMutex,networkMutex;
  uint64_t now=connectionExpiry("2026-10-23T00:00:00.000Z");int sends=0,commits=0;bool failCommit=false,failTerminalSave=false;
  std::string registered="old-working-host";std::vector<std::string> bodies;std::vector<std::wstring> paths;
  std::function<Json(const std::wstring&,const std::string&)> transport=[](const auto&,const auto&){return response("pending",true);};
  Fixture(){
    access.stateLock=[&](DWORD wait){return acquire(stateMutex,wait);};access.networkLock=[&](DWORD wait){return acquire(networkMutex,wait);};access.load=[&]{return state;};
    access.save=[&](const ConnectionRequest& value){if(failTerminalSave&&value.committed)throw std::runtime_error("Fixture terminal save failure");state=value;};
    access.send=[&](const Origin&,const std::wstring& path,const std::string& body){sends++;bodies.push_back(body);paths.push_back(path);return transport(path,body);};
    access.commit=[&](const Credentials& value,const std::string& base){commits++;require(state&&validToken(state->approved.token),"Approved secret was not sealed before commit");require(base=="old-working-host","Original registration identity was lost");if(failCommit)throw std::runtime_error("Fixture commit failure");require(value.hostId==hostId&&value.desktopId==desktopId&&value.token==token,"Wrong approved credentials");require(value.machineUuid==uuid,"Approved credentials are not bound to the requesting machine");registered=value.hostId;};
    access.currentHostId=[&]{return registered;};access.machineIdentity=[] {return std::string(uuid);};access.now=[&]{return now;};
  }
  ~Fixture(){for(auto& body:bodies)SecureZeroMemory(body.data(),body.size());}
  void begin(){beginConnectionRequest(access,L"https://broker.invalid","QA-WINDOWS",uuid,MULTITAP_HOST_VERSION_UTF8,key);}
  void advance(){now+=3000;}
};
void pendingPreservesRegistration(){Fixture f;f.begin();require(f.registered=="old-working-host"&&f.commits==0,"Pending request replaced a working registration");tickConnectionRequest(f.access);require(f.state->id==requestId&&f.sends==1,"Create response missing");tickConnectionRequest(f.access);f.now+=2999;tickConnectionRequest(f.access);require(f.sends==1,"Request polling exceeded three-second rate");f.now++;f.transport=[](const auto&,const auto&){return response("approved",false,true);};require(tickConnectionRequest(f.access),"Approved request did not apply");require(f.commits==1&&f.state->committed&&f.state->key.empty()&&f.state->approved.token.empty(),"Completed request retained proof or skipped registration");require(f.registered==hostId,"Approved registration was not selected");const auto publicState=publicConnectionRequest(f.state);require(publicState.find(key)==std::string::npos&&publicState.find(token)==std::string::npos&&publicState.find("requestKey")==std::string::npos&&publicState.find("hostToken")==std::string::npos,"Public state leaked a secret");}
// A request that was finished in an earlier run of the service stays on the disk and is no new registration.
void finishedRequestIsNoNewRegistration(){
  Fixture f;const auto load=[&]{return f.access.load();};std::string notified=committedConnectionHost(load);
  require(notified.empty()&&!connectionRequestPass(false,f.state,notified).changed,"Without a request a registration was reported");
  f.begin();require(committedConnectionHost(load).empty(),"A pending request was taken for a registration");
  tickConnectionRequest(f.access);f.advance();f.transport=[](const auto&,const auto&){return response("approved",false,true);};const bool applied=tickConnectionRequest(f.access);
  auto pass=connectionRequestPass(applied,f.state,notified);require(applied&&pass.changed&&!pass.active&&notified==hostId,"An approval while the service runs did not make it load the registration");
  require(!connectionRequestPass(false,f.state,notified).changed,"The same registration was reported twice");
  // The next run of the service: it reads the finished request before it loads the registration.
  auto next=committedConnectionHost(load);require(next==hostId&&!connectionRequestPass(false,f.state,next).changed,"A service start took its own registration for a new one and dropped its connection");
  // One finished by Host settings after that read is new to the service.
  std::string earlier;require(connectionRequestPass(false,f.state,earlier).changed&&earlier==hostId,"A registration finished beside the running service was missed");
  require(committedConnectionHost([]()->std::optional<ConnectionRequest>{throw ConnectionRequestUnreadable();}).empty(),"An unreadable request stopped the service's start");
}
void createApprovedNeedsStatus(){Fixture f;f.begin();f.transport=[](const auto&,const auto&){return response("approved",true,false);};tickConnectionRequest(f.access);require(f.state->status=="approved"&&!f.state->committed&&!f.commits,"Create acknowledgement was treated as credentials");require(JsonParser::parse(publicConnectionRequest(f.state)).get("status").string()=="pending","Uncommitted approval was labeled registered");f.advance();f.transport=[](const auto& path,const auto&){require(path==L"/api/v1/hosts/requests/status","Approved create did not recover through status");return response("approved",false,true);};require(tickConnectionRequest(f.access)&&f.commits==1,"Approval status could not complete registration");}
void lostCreateKeepsKey(){Fixture f;f.begin();f.transport=[](const auto&,const auto&)->Json{throw std::runtime_error("Fixture dropped create response");};tickConnectionRequest(f.access);require(f.state->id.empty()&&f.state->key==key,"Lost response replaced proof key");f.advance();f.transport=[](const auto&,const auto&){return response("pending",true);};tickConnectionRequest(f.access);require(f.bodies.size()==2&&f.bodies[0]==f.bodies[1],"Lost create was not retried idempotently");const auto savedVersion=f.state->version;beginConnectionRequest(f.access,L"https://broker.invalid","QA-WINDOWS",uuid,"99.99.99",std::string(43,'Z'));require(f.state->key==key&&f.state->version==savedVersion,"Pending upgrade changed request metadata/key");}
void failedCommitResumesSealedApproval(){Fixture f;f.begin();tickConnectionRequest(f.access);f.advance();f.transport=[](const auto&,const auto&){return response("approved",false,true);};f.failCommit=true;tickConnectionRequest(f.access);require(f.state->approved.token==token&&!f.state->committed&&f.registered=="old-working-host","Failed commit lost proof or previous registration");const int sends=f.sends;tickConnectionRequest(f.access);require(f.commits==1,"Failed commit ignored retry delay");f.advance();f.failCommit=false;require(tickConnectionRequest(f.access)&&f.sends==sends&&f.commits==2,"Restart-style recovery reissued rather than applying sealed approval");}
void terminalSaveFailureStillSignalsReload(){Fixture f;f.begin();tickConnectionRequest(f.access);f.advance();f.transport=[](const auto&,const auto&){return response("approved",false,true);};f.failTerminalSave=true;require(tickConnectionRequest(f.access)&&f.registered==hostId,"Completed credential write did not signal reload after acknowledgement-save failure");require(!f.state->committed&&f.state->approved.token==token,"Failed final marker discarded the recovery record");f.advance();f.failTerminalSave=false;require(tickConnectionRequest(f.access)&&f.state->committed,"Idempotent approval recovery failed");}
void lateApprovalAfterCancelIsDiscarded(){Fixture f;f.begin();tickConnectionRequest(f.access);f.advance();f.transport=[&](const auto&,const auto&){cancelConnectionRequest(f.access);return response("approved",false,true);};tickConnectionRequest(f.access);require(f.state->status=="cancelled"&&!f.commits&&f.registered=="old-working-host","Late approval overrode local cancellation");require(JsonParser::parse(publicConnectionRequest(f.state)).get("error").string()=="cancel_pending","Cancel acknowledgement wait was hidden");f.transport=[](const auto& path,const auto&){require(path==L"/api/v1/hosts/requests/cancel","Cancelled request did not reach cancellation route");return response("rejected");};tickConnectionRequest(f.access);require(f.state->cancelAcknowledged&&f.state->key.empty(),"Server cancellation did not retire proof key");}
void lateOldOriginCannotReplaceNewRequest(){Fixture f;f.begin();tickConnectionRequest(f.access);f.advance();f.transport=[&](const auto&,const auto&){cancelConnectionRequest(f.access);f.state->cancelAcknowledged=true;beginConnectionRequest(f.access,L"https://other.invalid","QA-WINDOWS",uuid,MULTITAP_HOST_VERSION_UTF8,std::string(43,'N'));return response("approved",false,true);};tickConnectionRequest(f.access);require(f.state->origin==L"https://other.invalid"&&f.state->key==std::string(43,'N')&&f.commits==0,"Old-origin response replaced newer request");}
void cancellationRecoversUnknownId(){Fixture f;f.begin();cancelConnectionRequest(f.access);tickConnectionRequest(f.access);require(f.state->status=="cancelled"&&f.state->id==requestId&&!f.state->cancelAcknowledged,"Cancelled lost-create request could not recover its ID");f.advance();f.transport=[](const auto& path,const auto&){require(path==L"/api/v1/hosts/requests/cancel","Recovered ID did not cancel");return response("rejected");};tickConnectionRequest(f.access);require(f.state->cancelAcknowledged,"Recovered cancellation was not acknowledged");}
void approvedCancellationContinuesRegistration(){Fixture f;f.begin();tickConnectionRequest(f.access);cancelConnectionRequest(f.access);f.transport=[](const auto&,const auto&)->Json{throw BrokerHttpError(409,"host_request_already_approved");};tickConnectionRequest(f.access);require(f.state->status=="pending"&&f.state->error=="already_approved"&&f.state->key==key&&!f.commits,"Approved cancel conflict lost recoverable proof");f.advance();f.transport=[](const auto&,const auto&){return response("approved",false,true);};require(tickConnectionRequest(f.access)&&f.state->committed,"Issued approval was not recovered after cancellation conflict");}
void invalidApprovalDoesNotCommit(){Fixture f;f.begin();tickConnectionRequest(f.access);f.advance();f.transport=[](const auto&,const auto&){auto value=response("approved",false,true);std::get<Json::Object>(std::get<Json::Object>(value.value)["credentials"].value)["hostToken"].value=std::string("invalid");return value;};tickConnectionRequest(f.access);require(f.commits==0&&f.registered=="old-working-host"&&f.state->error=="invalid_response","Invalid approved credential reached storage");}
void expiredRejectedAndWrongMachineStop(){for(const auto* state:{"expired","rejected"}){Fixture f;f.begin();f.transport=[&](const auto&,const auto&){return response(state,true);};tickConnectionRequest(f.access);f.advance();tickConnectionRequest(f.access);require(f.sends==1&&!f.state->active()&&f.state->key.empty(),"Terminal request kept polling or retained proof");}Fixture f;f.begin();f.access.machineIdentity=[] {return std::string(hostId);};tickConnectionRequest(f.access);require(f.sends==0&&f.state->status=="rejected"&&f.state->error=="machine_identity_changed","Cloned/mismatched VM request reached server");}
void actualDesktopIdContract(){require(!connectionUuid(desktopId)&&connectionDesktopId(desktopId),"Real pve-149 desktop ID rejected or mistaken for UUID");require(connectionDesktopId("A")&&connectionDesktopId(std::string(80,'z'))&&connectionDesktopId("pve_149"),"Valid server desktop ID rejected");for(const auto& value:{std::string(),std::string("../pve-149"),std::string("_pve-149"),std::string("pve.149"),std::string(81,'a'),std::string("한글")})require(!connectionDesktopId(value),"Invalid server desktop ID accepted");}
void networkLeaseAndReplacementGuards(){Fixture f;f.begin();auto network=f.access.networkLock(0);require(!tickConnectionRequest(f.access)&&!f.sends,"Concurrent network owner was ignored");network.reset();tickConnectionRequest(f.access);bool rejected=false;try{beginConnectionRequest(f.access,L"https://other.invalid","QA-WINDOWS",uuid,MULTITAP_HOST_VERSION_UTF8,std::string(43,'N'));}catch(...){rejected=true;}require(rejected&&f.state->key==key,"Active request was silently replaced");cancelConnectionRequest(f.access);rejected=false;try{f.begin();}catch(...){rejected=true;}require(rejected,"Unacknowledged cancellation allowed a conflicting new key");}
void parsingAndEntropy(){require(connectionExpiry("2024-02-29T12:34:56.123Z")>0,"Valid leap-day expiry rejected");for(const auto* value:{"2023-02-29T00:00:00.000Z","2026-10-23T24:00:00.000Z","2026-10-23T00:00:00+00:00","2026-10-23T00:00:00.00Z"}){bool failed=false;try{connectionExpiry(value);}catch(...){failed=true;}require(failed,"Malformed expiry accepted");}const auto a=connectionRequestKey(),b=connectionRequestKey(),c=connectionRequestKey();require(validToken(a)&&validToken(b)&&validToken(c)&&a!=b&&b!=c&&a!=c,"OS random proof key generation failed");}
void actualMachineDpapiDummy(){std::string text="Multitap-pending-QA-dummy-no-real-credential";DATA_BLOB source{DWORD(text.size()),reinterpret_cast<BYTE*>(text.data())},sealed{},plain{};winCheck(CryptProtectData(&source,L"Multitap request QA dummy",nullptr,nullptr,nullptr,CRYPTPROTECT_LOCAL_MACHINE|CRYPTPROTECT_UI_FORBIDDEN,&sealed),"Dummy request encryption");DATA_BLOB encrypted{sealed.cbData,sealed.pbData};winCheck(CryptUnprotectData(&encrypted,nullptr,nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&plain),"Dummy request decryption");const bool matched=plain.cbData==text.size()&&std::memcmp(plain.pbData,text.data(),text.size())==0;SecureZeroMemory(plain.pbData,plain.cbData);LocalFree(plain.pbData);LocalFree(sealed.pbData);require(matched,"Actual machine DPAPI dummy roundtrip failed");}
void aclPolicy(){for(const auto* sddl:{L"D:P(A;;FA;;;SY)(A;;FA;;;BA)",L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FR;;;BU)",L"D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FW;;;BU)"}){PSECURITY_DESCRIPTOR descriptor=nullptr;winCheck(ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl,SDDL_REVISION_1,&descriptor,nullptr),"QA private ACL descriptor");PACL dacl=nullptr;BOOL present=FALSE,defaulted=FALSE;winCheck(GetSecurityDescriptorDacl(descriptor,&present,&dacl,&defaulted),"QA private ACL read");const bool safe=privateConnectionAcl(dacl);LocalFree(descriptor);require(safe==(std::wstring(sddl)==L"D:P(A;;FA;;;SY)(A;;FA;;;BA)"),"Public read/write ACL accepted for machine-DPAPI request");}}
// host-request-code-v1: the same vector as server/test/host-requests.test.mjs.
void verificationCodeMatchesBroker(){
  require(connectionVerificationCode(key)=="49J2-HQP1","Request code differs from the broker derivation");
  require(connectionVerificationCode(std::string(43,'N'))!=connectionVerificationCode(key),"Different request keys produced one code");
  require(std::wstring(connectionRequestHeaders).find(L"\r\nX-Multitap-Host-Request-Code: v1\r\n")!=std::wstring::npos,"Requests do not declare that the Host shows the code");
  Fixture f;f.begin();require(JsonParser::parse(publicConnectionRequest(f.state)).get("verificationCode").string()=="49J2-HQP1","A request awaiting approval does not show its code");
  tickConnectionRequest(f.access);const auto shown=publicConnectionRequest(f.state);require(JsonParser::parse(shown).get("verificationCode").string()=="49J2-HQP1"&&shown.find(key)==std::string::npos,"Pending code missing or the key leaked");
  f.advance();f.transport=[](const auto&,const auto&){return response("approved",false,true);};tickConnectionRequest(f.access);
  require(std::holds_alternative<std::nullptr_t>(JsonParser::parse(publicConnectionRequest(f.state)).get("verificationCode").value),"A completed registration still shows a code");
  Fixture rejected;rejected.begin();rejected.transport=[](const auto&,const auto&){return response("rejected",true);};tickConnectionRequest(rejected.access);
  require(std::holds_alternative<std::nullptr_t>(JsonParser::parse(publicConnectionRequest(rejected.state)).get("verificationCode").value),"A rejected request still shows a code");
}
// A refusal before the server holds the request says why and shows no
// verification code (the console has nothing to compare it with); the Host
// keeps its key and sends the same request again.
void refusedCreateSaysWhy(){
  struct Refusal{DWORD status;const char* code;const char* error;};
  for(const auto& refusal:{Refusal{428,"proxmox_setup_required","server_setup_required"},Refusal{429,"host_request_capacity","server_busy"},Refusal{429,"too_many_host_requests","server_busy"},Refusal{409,"host_request_pending","requests_pending"},Refusal{409,"host_request_conflict","request_refused"},Refusal{400,"invalid_host_metadata","request_refused"},Refusal{403,"origin_not_allowed","request_refused"},Refusal{503,"admin_unavailable","network_unavailable"},Refusal{502,"","network_unavailable"}}){
    Fixture f;f.begin();f.transport=[&](const auto&,const auto&)->Json{throw BrokerHttpError(refusal.status,refusal.code);};
    tickConnectionRequest(f.access);
    const auto shown=JsonParser::parse(publicConnectionRequest(f.state));
    require(f.state->status=="pending"&&f.state->id.empty()&&f.state->key==key&&f.state->error==refusal.error,"A refused request lost its key or its reason");
    require(shown.get("error").string()==refusal.error&&std::holds_alternative<std::nullptr_t>(shown.get("verificationCode").value),"A request the server did not take shows a code, or no reason");
    require(shown.get("cancelProtocol").string()=="cancel-request-v1"&&shown.get("cancelRevision").string()==connectionCancellationRevision(*f.state),"A refused request cannot be cancelled");
    f.advance();f.transport=[](const auto&,const auto&){return response("pending",true);};tickConnectionRequest(f.access);
    const auto taken=JsonParser::parse(publicConnectionRequest(f.state));
    require(f.bodies.size()==2&&f.bodies[0]==f.bodies[1]&&f.state->id==requestId&&f.state->error.empty()&&taken.get("verificationCode").string()=="49J2-HQP1","The request the server took later is another one, or shows no code");
  }
  // A status check the server refuses keeps the code: the server holds the request.
  Fixture f;f.begin();tickConnectionRequest(f.access);f.advance();f.transport=[](const auto&,const auto&)->Json{throw BrokerHttpError(429,"too_many_host_request_polls");};tickConnectionRequest(f.access);
  require(f.state->error=="network_unavailable"&&JsonParser::parse(publicConnectionRequest(f.state)).get("verificationCode").string()=="49J2-HQP1","A request the server holds lost its code on a refused status check");
}
// The request's life is counted on this Windows' clock from the server's
// answers; the server's own time is not compared with it. A clock an hour
// ahead of the server's, or two days behind it, still asks and registers.
void clockOffsetStillRegisters(){
  for(const int64_t offset:{int64_t(60*60*1000),-int64_t(2*24*60*60*1000)}){
    Fixture f;f.now=uint64_t(int64_t(f.now)+offset);f.begin();tickConnectionRequest(f.access);const auto taken=f.now;
    require(f.state->id==requestId&&f.state->error.empty(),"An answer was refused for the clock's offset");
    f.advance();tickConnectionRequest(f.access);
    require(f.sends==2&&f.state->status=="pending"&&f.state->key==key,"A clock off the server's ended the request at once");
    // Shown on this Windows' clock: ten minutes from the server taking it.
    require(connectionExpiry(JsonParser::parse(publicConnectionRequest(f.state)).get("expiresAt").string())==taken+10*60*1000,"The request's deadline is not shown on this Windows' clock");
    // One answer lost: the Host asks again (ten minutes from the last answer).
    f.transport=[](const auto&,const auto&)->Json{throw std::runtime_error("Fixture dropped status response");};f.advance();tickConnectionRequest(f.access);
    require(f.sends==3&&f.state->status=="pending"&&f.state->key==key&&f.state->failures==1,"A lost answer was not counted");
    f.advance();f.transport=[](const auto&,const auto&){return response("approved",false,true);};
    require(tickConnectionRequest(f.access)&&f.state->committed,"A clock off the server's ended the request at a lost answer, or never completed the approval");
  }
  // Windows setting its clock hours forward during the request: the server
  // still answers, so the Host still asks.
  Fixture f;f.begin();tickConnectionRequest(f.access);f.now+=9*60*60*1000ULL;tickConnectionRequest(f.access);
  require(f.sends==2&&f.state->status=="pending"&&f.state->key==key,"A clock set forward during the request ended it");
}
// The Host stops asking ten minutes after the server last answered, and only
// while it gets no answer: a request the server took late (after refusals) is
// not ended by the time the refusals began.
void deadlineFollowsTheServer(){
  {Fixture f;f.begin();const auto begun=f.now;f.transport=[](const auto&,const auto&)->Json{throw BrokerHttpError(428,"proxmox_setup_required");};
    while(f.now<begun+5*60*1000){tickConnectionRequest(f.access);f.now+=30000;}
    f.transport=[](const auto&,const auto&){return response("pending",true);};tickConnectionRequest(f.access);require(f.state->id==requestId,"The late answer was not taken");
    f.now=begun+10*60*1000+1;const int sends=f.sends;tickConnectionRequest(f.access);
    require(f.sends==sends+1&&f.state->status=="pending"&&f.state->key==key,"A request the server took late ended ten minutes after the first refusal");}
  {Fixture f;f.begin();tickConnectionRequest(f.access);const auto answered=f.now;f.transport=[](const auto&,const auto&)->Json{throw std::runtime_error("Fixture network down");};
    f.advance();tickConnectionRequest(f.access);require(f.state->status=="pending"&&f.state->failures==1,"A lost answer was not counted");
    f.now=answered+10*60*1000;tickConnectionRequest(f.access);
    require(f.state->status=="expired"&&f.state->key.empty()&&!f.state->active(),"A request the server stopped answering never ended");}
  {Fixture f;f.begin();f.transport=[](const auto&,const auto&)->Json{throw BrokerHttpError(428,"proxmox_setup_required");};tickConnectionRequest(f.access);
    f.now+=10*60*1000;const int sends=f.sends;tickConnectionRequest(f.access);
    require(f.sends==sends&&f.state->status=="expired"&&f.state->error=="server_setup_required"&&f.state->key.empty(),"A request refused for ten minutes did not end with its reason");}
}
bool actualKernelMutex(){if(!elevated())return false;const auto name=L"Global\\MultitapHost.QA.Pending."+randomName();auto owner=nativeConnectionLock(name.c_str(),0);require(bool(owner),"Owned QA kernel mutex could not be acquired");bool excluded=false;std::thread contender([&]{try{excluded=!nativeConnectionLock(name.c_str(),0);}catch(...){}});contender.join();require(excluded,"Second thread entered the same pending network mutex");owner.reset();bool released=false;std::thread successor([&]{try{released=bool(nativeConnectionLock(name.c_str(),100));}catch(...){}});successor.join();require(released,"QA kernel mutex did not release");return true;}
int targetedCancellation(){
  int passed=0;
  {Fixture f;f.begin();const auto shown=JsonParser::parse(publicConnectionRequest(f.state));
    const auto revision=shown.get("cancelRevision").string();
    require(shown.get("cancelProtocol").string()=="cancel-request-v1"&&revision.size()==64,"Exact cancellation protocol/identity unavailable");
    require(publicConnectionRequest(f.state).find(key)==std::string::npos,"Cancellation identity leaked its protected key");
    // Preserve the lost-create recovery path: no broker ID exists at consent.
    require(f.state->id.empty(),"Unknown-ID fixture unexpectedly had an ID");
    cancelConnectionRequestV1(f.access,revision);tickConnectionRequest(f.access);
    require(f.state->status=="cancelled"&&f.state->id==requestId&&!f.state->cancelAcknowledged,"Targeted unknown-ID cancellation lost recovery");++passed;}
  {Fixture f;f.begin();const auto revision=connectionCancellationRevision(*f.state);
    tickConnectionRequest(f.access);
    require(!f.state->id.empty()&&connectionCancellationRevision(*f.state)==revision,"Broker ID/expiry refresh changed the SAME request identity");
    cancelConnectionRequestV1(f.access,revision);require(f.state->status=="cancelled","Same request could not be cancelled after ID recovery");++passed;}
  {Fixture f;f.begin();const auto revision=connectionCancellationRevision(*f.state);
    // Replace while taking the native lock, after any possible caller precheck.
    const auto acquire=f.access.stateLock;
    f.access.stateLock=[&](DWORD timeout){auto lock=acquire(timeout);if(lock){f.state->key=std::string(43,'N');++f.state->createdAt;}return lock;};
    bool refused=false;try{cancelConnectionRequestV1(f.access,revision);}catch(...){refused=true;}
    require(refused&&f.state->status=="pending"&&f.state->key==std::string(43,'N')&&f.sends==0&&f.commits==0,"Earlier consent cancelled a successor under the state lock");++passed;}
  {Fixture f;f.begin();const auto revision=connectionCancellationRevision(*f.state);
    f.state->committed=true;f.state->status="approved";bool refused=false;
    try{cancelConnectionRequestV1(f.access,revision);}catch(...){refused=true;}
    require(refused&&f.state->committed&&f.state->status=="approved"&&f.registered=="old-working-host","Targeted cancellation changed a completed registration");++passed;}
  {Fixture f;f.begin();for(const auto& revision:{std::string(),std::string(63,'a'),std::string(64,'A'),std::string(64,'0')}){
      bool refused=false;try{cancelConnectionRequestV1(f.access,revision);}catch(...){refused=true;}
      require(refused&&f.state->status=="pending"&&!f.sends&&!f.commits,"Invalid/stale cancellation identity mutated the pending request");
    }++passed;}
  {Fixture f;f.begin();const auto revision=connectionCancellationRevision(*f.state);f.state.reset();bool refused=false;
    try{cancelConnectionRequestV1(f.access,revision);}catch(...){refused=true;}
    require(refused&&!f.state&&!f.sends&&!f.commits,"Absent target cancellation acted on another state");++passed;}
  return passed;
}
}
int main(){try{pendingPreservesRegistration();finishedRequestIsNoNewRegistration();createApprovedNeedsStatus();lostCreateKeepsKey();failedCommitResumesSealedApproval();terminalSaveFailureStillSignalsReload();lateApprovalAfterCancelIsDiscarded();lateOldOriginCannotReplaceNewRequest();cancellationRecoversUnknownId();approvedCancellationContinuesRegistration();invalidApprovalDoesNotCommit();expiredRejectedAndWrongMachineStop();actualDesktopIdContract();networkLeaseAndReplacementGuards();parsingAndEntropy();actualMachineDpapiDummy();aclPolicy();verificationCodeMatchesBroker();refusedCreateSaysWhy();clockOffsetStillRegisters();deadlineFollowsTheServer();const auto cancellationCases=targetedCancellation();const bool kernelMutex=actualKernelMutex();std::cout<<"{\"kind\":\"pending-host-connection-components\",\"approvedPve149Fixture\":true,\"injectedStateTransportCases\":17,\"targetedCancellationCases\":"<<cancellationCases<<",\"osCryptoRandomKeys\":3,\"privateAclDescriptorCases\":3,\"actualOwnedKernelMutexExclusion\":"<<(kernelMutex?"true":"false")<<",\"machineDpapiDummyRoundtrip\":true,\"actualBrokerRequest\":false,\"programDataWritten\":false,\"installedServiceChanged\":false,\"driverChanged\":false}\n";return 0;}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
