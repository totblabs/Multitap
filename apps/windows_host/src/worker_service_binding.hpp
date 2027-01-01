#pragma once
#include "native_stream_launch.hpp"
#include "worker_token.hpp"

namespace host {
// Session0 must not depend on a user's ability to OpenProcess(LocalSystem).
// Delegate only query + wait rights to this exact suspended, owned child, then
// communicate its target-process handle over the PID-authenticated private pipe.
// No handle inheritance, process DACL change or token privilege change is used.
// `person`: the person's ordinary token (worker_token.hpp ordinaryWorkerToken),
// given to the child the same way; 0 for a worker that runs with it already,
// all ones when it needs one and could not be given it.
// `crash`: the page this worker writes into when it crashes (crash_stack.hpp), 0 for none.
struct WorkerServiceBinding {
  NativeStreamProcessIdentity service;
  DWORD workerPid=0;
  uint64_t handle=0;
  std::string nonce;
  uint64_t person=0;
  uint64_t crash=0;
};
inline WorkerServiceBinding createWorkerServiceBinding(HANDLE child,HANDLE person=nullptr) {
  WorkerServiceBinding result;result.service=nativeStreamProcessIdentity(GetCurrentProcess());
  result.workerPid=GetProcessId(child);result.nonce=nativeBaselineDigest(utf8(randomName()));
  if(!result.service.pid||!result.service.created||!result.workerPid||result.workerPid==result.service.pid||WaitForSingleObject(child,0)!=WAIT_TIMEOUT)
    throw std::runtime_error("Invalid owned worker service binding");
  HANDLE remote=nullptr;
  winCheck(DuplicateHandle(GetCurrentProcess(),GetCurrentProcess(),child,&remote,
      PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,0),"Delegate owned service query handle");
  result.handle=uint64_t(reinterpret_cast<uintptr_t>(remote));
  if(person){
    // INVALID_HANDLE_VALUE is one that could not be made. It is never duplicated: to Windows it names this very process.
    HANDLE token=nullptr;if(person==INVALID_HANDLE_VALUE||!DuplicateHandle(GetCurrentProcess(),person,child,&token,TOKEN_QUERY|TOKEN_IMPERSONATE,FALSE,0))token=INVALID_HANDLE_VALUE;
    result.person=uint64_t(reinterpret_cast<uintptr_t>(token));
  }
  return result;
}
inline std::string workerServiceBindingPacket(const WorkerServiceBinding& binding) {
  return "{\"type\":\"worker.service.bind\",\"servicePid\":"+std::to_string(binding.service.pid)+
    ",\"serviceCreated\":"+jsonQuote(nativeStreamU64(binding.service.created))+
    ",\"workerPid\":"+std::to_string(binding.workerPid)+",\"handle\":"+jsonQuote(nativeStreamU64(binding.handle))+
    ",\"nonce\":"+jsonQuote(binding.nonce)+",\"person\":"+jsonQuote(nativeStreamU64(binding.person))+",\"crash\":"+jsonQuote(nativeStreamU64(binding.crash))+'}';
}
inline WinHandle acceptWorkerServiceBinding(const Json& value,DWORD peer,std::string& nonce) {
  nativeStreamJournalFields(value,8);
  const NativeStreamProcessIdentity service{nativeStreamJournalU32(value.get("servicePid"),1,UINT32_MAX-1),parseNativeStreamU64(value.get("serviceCreated"))};
  const auto raw=parseNativeStreamU64(value.get("handle"));const auto correlation=value.get("nonce").string();
  if(value.get("type").string()!="worker.service.bind"||service.pid!=peer||!service.created||
      nativeStreamJournalU32(value.get("workerPid"),1,UINT32_MAX-1)!=GetCurrentProcessId()||
      !nativeRecoveryHex(correlation)||!raw||raw>UINTPTR_MAX||raw==UINTPTR_MAX)
    throw std::runtime_error("Invalid owned service binding packet");
  const HANDLE handle=reinterpret_cast<HANDLE>(uintptr_t(raw));DWORD flags=0;
  // Do not adopt/close an arbitrary local handle when validation fails.
  if(!GetHandleInformation(handle,&flags)||(flags&HANDLE_FLAG_INHERIT)||
      nativeStreamProcessIdentity(handle)!=service||WaitForSingleObject(handle,0)!=WAIT_TIMEOUT)
    throw std::runtime_error("Owned service lifetime is not verified");
  nonce=correlation;return WinHandle(handle);
}
// The ordinary token out of an accepted packet; empty when the service had none
// to give. It must be of this worker's own user and session, the ordinary half
// of a split token, and one that can be put on a thread.
inline WinHandle acceptWorkerPersonToken(const Json& value) {
  const auto raw=parseNativeStreamU64(value.get("person"));if(!raw)return {};
  HANDLE own=nullptr;winCheck(OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&own),"Worker token");const WinHandle mine(own);
  const HANDLE handle=reinterpret_cast<HANDLE>(uintptr_t(raw));DWORD flags=0;
  // Do not adopt/close an arbitrary local handle when validation fails.
  if(raw>UINTPTR_MAX||raw==UINTPTR_MAX||!GetHandleInformation(handle,&flags)||(flags&HANDLE_FLAG_INHERIT)||
      workerTokenValue<TOKEN_TYPE>(handle,TokenType)!=TokenImpersonation||
      workerTokenValue<SECURITY_IMPERSONATION_LEVEL>(handle,TokenImpersonationLevel)!=SecurityImpersonation||
      workerTokenValue<TOKEN_ELEVATION_TYPE>(handle,TokenElevationType)!=TokenElevationTypeLimited||
      workerTokenValue<DWORD>(handle,TokenSessionId)!=workerTokenValue<DWORD>(mine.value,TokenSessionId)||
      !EqualSid(reinterpret_cast<const TOKEN_USER*>(workerTokenInfo(handle,TokenUser).data())->User.Sid,reinterpret_cast<const TOKEN_USER*>(workerTokenInfo(mine.value,TokenUser).data())->User.Sid))
    throw std::runtime_error("The worker's ordinary token is not verified");
  return WinHandle(handle);
}
// What this worker's SelectionScopes put on (native/windows_clipboard/clipboard.hpp): that token, or nothing for a worker that runs with it
// already. A missing or a wrong one costs the person copied files, never the stream: what is returned then is no token, which no thread can
// put on, so that a copy of files is refused at its paste instead of being opened with the full token. `failure` goes into the stream's
// records (hostAction 200 stage 264): 0 all is well, 1 the service could not give it, 2 what it gave is not that token.
inline HANDLE workerSelectionToken(const Json& value,uint32_t& failure)noexcept{
  failure=2;
  try{
    if(parseNativeStreamU64(value.get("person"))==UINT64_MAX)failure=1;
    WinHandle token=acceptWorkerPersonToken(value);failure=0;return std::exchange(token.value,nullptr);
  }catch(...){return INVALID_HANDLE_VALUE;}
}
inline std::string workerServiceBindingAck(const NativeStreamProcessIdentity& service,const std::string& nonce) {
  return "{\"type\":\"worker.service.bound\",\"servicePid\":"+std::to_string(service.pid)+
    ",\"serviceCreated\":"+jsonQuote(nativeStreamU64(service.created))+",\"workerPid\":"+
    std::to_string(GetCurrentProcessId())+",\"nonce\":"+jsonQuote(nonce)+'}';
}
inline bool workerServiceBindingAckMatches(const Json& value,const WorkerServiceBinding& binding) {
  try{nativeStreamJournalFields(value,5);return value.get("type").string()=="worker.service.bound"&&
    nativeStreamJournalU32(value.get("servicePid"),1,UINT32_MAX-1)==binding.service.pid&&
    parseNativeStreamU64(value.get("serviceCreated"))==binding.service.created&&
    nativeStreamJournalU32(value.get("workerPid"),1,UINT32_MAX-1)==binding.workerPid&&
    value.get("nonce").string()==binding.nonce;}catch(...){return false;}
}
inline WinHandle duplicateWorkerServiceQueryHandle(HANDLE source) {
  HANDLE local=nullptr;winCheck(DuplicateHandle(GetCurrentProcess(),source,GetCurrentProcess(),&local,
    PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,0),"Retain owned service query handle");return WinHandle(local);
}
}
