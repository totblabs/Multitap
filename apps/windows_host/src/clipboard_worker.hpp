#pragma once
#include "machine.hpp"
#include "clipboard.hpp"
#include "storage.hpp"
#include "change_watch.hpp"
#include "request_sequence.hpp"
#include "ack_window.hpp"
#include "pull.hpp"
#include "clipboard_diagnostic.hpp"
#include "clipboard_reconnect.hpp"
#include "clipboard_operation_state.hpp"
#include "clipboard_drop.hpp"
#include "settled_selection.hpp"
#include <condition_variable>
#include <deque>
#include <functional>

namespace host {
namespace clip = multitap::clipboard;
inline bool clipboardRequestId(const std::string& id) { return !id.empty() && id.size() <= 64 && id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") == std::string::npos; }
// Standard base64 with padding, appended in place. CryptBinaryToStringA took ~300 us per 45 KiB chunk (150 MB/s), the whole of the
// Host's per-chunk cost; this table loop gives the same text (clipboard_pull_cancel_test compares them) several times faster.
inline void clipboardAppendBase64(std::string& out,const uint8_t* data,size_t size){
  static constexpr char table[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  const size_t start=out.size();out.resize(start+(size+2)/3*4);char* to=out.data()+start;size_t at=0;
  for(;at+3<=size;at+=3,to+=4){const uint32_t v=(uint32_t(data[at])<<16)|(uint32_t(data[at+1])<<8)|data[at+2];to[0]=table[v>>18];to[1]=table[(v>>12)&63];to[2]=table[(v>>6)&63];to[3]=table[v&63];}
  if(at<size){uint32_t v=uint32_t(data[at])<<16;const bool two=at+1<size;if(two)v|=uint32_t(data[at+1])<<8;to[0]=table[v>>18];to[1]=table[(v>>12)&63];to[2]=two?table[(v>>6)&63]:'=';to[3]='=';}
}
inline std::string clipboardBase64(const std::vector<uint8_t>& bytes){std::string out;clipboardAppendBase64(out,bytes.data(),bytes.size());return out;}
// Canonical base64 only: whole quads of the standard alphabet, padding only at the end, and the unused bits of a padded last quad
// zero; exactly the texts that re-encode to themselves (checked here instead of re-encoding, which cost as much as the decode).
inline std::vector<uint8_t> clipboardChunk(const std::string& text,size_t maxBytes=32768) {
  if(text.empty()||text.size()>(maxBytes+2)/3*4||text.size()%4)throw std::runtime_error("Invalid clipboard chunk size");
  static const auto values=[]{std::array<int8_t,256> v{};v.fill(-1);const char table[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";for(int i=0;i<64;++i)v[uint8_t(table[i])]=int8_t(i);return v;}();
  const size_t pad=text.back()!='='?0:text[text.size()-2]=='='?2:1;const size_t length=text.size()/4*3-pad;
  if(!length||length>maxBytes)throw std::runtime_error("Invalid clipboard chunk size");
  std::vector<uint8_t> out(length);const auto* in=reinterpret_cast<const uint8_t*>(text.data());uint8_t* to=out.data();int bad=0;
  for(size_t quad=text.size()/4-1;quad;--quad,in+=4,to+=3){
    const int a=values[in[0]],b=values[in[1]],c=values[in[2]],d=values[in[3]];bad|=a|b|c|d;
    const uint32_t v=(uint32_t(a&63)<<18)|(uint32_t(b&63)<<12)|(uint32_t(c&63)<<6)|uint32_t(d&63);
    to[0]=uint8_t(v>>16);to[1]=uint8_t(v>>8);to[2]=uint8_t(v);
  }
  const int a=values[in[0]],b=values[in[1]],c=pad==2?0:values[in[2]],d=pad?0:values[in[3]];
  if((bad|a|b|c|d)<0||(pad==2&&(b&15))||(pad==1&&(c&3)))throw std::runtime_error("Noncanonical clipboard base64");
  const uint32_t v=(uint32_t(a)<<18)|(uint32_t(b)<<12)|(uint32_t(c)<<6)|uint32_t(d);
  to[0]=uint8_t(v>>16);if(pad<2)to[1]=uint8_t(v>>8);if(!pad)to[2]=uint8_t(v);
  return out;
}
inline std::string clipboardDigest(const std::vector<uint8_t>& bytes) {
  BCRYPT_ALG_HANDLE algorithm=nullptr;BCRYPT_HASH_HANDLE hash=nullptr;check(BCryptOpenAlgorithmProvider(&algorithm,BCRYPT_SHA256_ALGORITHM,nullptr,0),"Clipboard SHA256 provider");
  // BCryptDestroyHash must run before its caller-owned object buffer is freed.
  std::vector<BYTE> object;
  struct Cleanup{BCRYPT_ALG_HANDLE algorithm;BCRYPT_HASH_HANDLE* hash;~Cleanup(){if(*hash)BCryptDestroyHash(*hash);BCryptCloseAlgorithmProvider(algorithm,0);}} cleanup{algorithm,&hash};
  DWORD size=0,got=0;check(BCryptGetProperty(algorithm,BCRYPT_OBJECT_LENGTH,reinterpret_cast<PUCHAR>(&size),sizeof(size),&got,0),"Clipboard SHA256 size");object.resize(size);check(BCryptCreateHash(algorithm,&hash,object.data(),size,nullptr,0,0),"Clipboard SHA256 create");if(!bytes.empty())check(BCryptHashData(hash,const_cast<PUCHAR>(bytes.data()),ULONG(bytes.size()),0),"Clipboard SHA256 data");std::array<BYTE,32> digest{};check(BCryptFinishHash(hash,digest.data(),DWORD(digest.size()),0),"Clipboard SHA256 finish");const char hex[]="0123456789abcdef";std::string out;for(auto value:digest){out+=hex[value>>4];out+=hex[value&15];}return out;
}
inline bool clipboardDesktopReady() {
  DWORD session=0;ProcessIdToSessionId(GetCurrentProcessId(),&session);if(!session||!interactiveDesktopAvailable())return false;
  wchar_t desktop[64]{};DWORD needed=0;if(!GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),UOI_NAME,desktop,sizeof(desktop),&needed)||_wcsicmp(desktop,L"Default"))return false;
  return true;
}
// This session is in front and unlocked, whichever of its desktops shows: a UAC prompt or Ctrl+Alt+Del only covers the person's
// desktop, the lock screen and another person's session take it away.
inline bool clipboardSessionOpen() {
  DWORD session=0;if(!ProcessIdToSessionId(GetCurrentProcessId(),&session)||!session)return false;
  LPWSTR buffer=nullptr;DWORD length=0;bool open=false;
  if(WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE,session,WTSSessionInfoEx,&buffer,&length)&&length>=sizeof(WTSINFOEXW)){
    const auto* info=reinterpret_cast<const WTSINFOEXW*>(buffer);open=info->Level==1&&info->Data.WTSInfoExLevel1.SessionState==WTSActive&&info->Data.WTSInfoExLevel1.SessionFlags==WTS_SESSIONSTATE_UNLOCK;}
  if(buffer)WTSFreeMemory(buffer);return open;
}
inline bool clipboardRuntimeReady() {
  if(!clipboardDesktopReady())return false;
  const auto owner=CreateWindowExW(0,L"STATIC",L"Multitap Clipboard",0,0,0,0,0,HWND_MESSAGE,nullptr,GetModuleHandleW(nullptr),nullptr);if(!owner)return false;DestroyWindow(owner);return true;
}
inline std::filesystem::path clipboardTransferParent() {
  PWSTR local=nullptr;check(SHGetKnownFolderPath(FOLDERID_LocalAppData,KF_FLAG_DEFAULT,nullptr,&local),"Clipboard local storage");std::filesystem::path parent(local);CoTaskMemFree(local);parent/=L"Multitap";parent/=L"ClipboardTransfers";
  return parent;
}
struct ClipboardWorkerAccess {
  std::function<clip::Snapshot(HWND,bool,bool)> read=[](HWND window,bool text,bool files){return clip::read(window,text,files);};
  std::function<DWORD(HWND,const std::wstring&,std::optional<DWORD>)> putText=[](HWND window,const std::wstring& text,std::optional<DWORD> expected){return clip::putText(window,text,expected);};
  std::function<DWORD(HWND,const std::vector<std::filesystem::path>&,std::optional<DWORD>)> putFiles=[](HWND window,const std::vector<std::filesystem::path>& files,std::optional<DWORD> expected){return clip::putFiles(window,files,expected);};
  // The formats profile reads rich text and images as well (see clip::ReadOptions).
  std::function<clip::Snapshot(HWND,const clip::ReadOptions&)> readFormats=[](HWND window,const clip::ReadOptions& options){return clip::read(window,options);};
  // The paste-pull profile publishes the peer's offer as an OLE data object (virtual files) on this worker's STA thread.
  std::function<DWORD(const std::shared_ptr<clip::PullOffer>&,std::optional<DWORD>)> publishOffer=[](const std::shared_ptr<clip::PullOffer>& offer,std::optional<DWORD> expected){return clip::publishPullOffer(offer,expected);};
  std::function<bool(const std::shared_ptr<clip::PullOffer>&)> offerCurrent=[](const std::shared_ptr<clip::PullOffer>& offer){return clip::pullOfferIsCurrent(offer);};
  // Clears the clipboard when (and only when) that offer is still on it; returns the sequence after clearing it, 0 when nothing was touched.
  std::function<DWORD(const std::shared_ptr<clip::PullOffer>&)> withdrawOffer=[](const std::shared_ptr<clip::PullOffer>& offer){return clip::withdrawPullOffer(offer);};
  // A paste on the PC of copied virtual files that were not read at copy time (clip::stageDeferred).
  std::function<std::shared_ptr<clip::StagedSource>(const clip::VirtualStageOptions&)> stageVirtual=[](const clip::VirtualStageOptions& options){return clip::stageVirtualFiles(nullptr,options);};
  clip::ChangeWatchAccess watch;
  // Asked while the desktop is away: whether what was copied here may still be read for a paste on the PC (ClipboardWorker::pasteOpen).
  std::function<bool()> sessionOpen=clipboardSessionOpen;
  // Which kinds of content are on the clipboard (a bit mask, diagnostics only; no content is read).
  std::function<uint32_t()> formats=[]{return clip::availableFormats();};
  // How a received rich text / image / folder tree is published; unset members publish on the Windows clipboard (QA stand-ins replace them).
  clip::Publishers publishers;
  std::function<uint64_t()> monotonic=[]{return GetTickCount64();};
  // How long the PC may leave a copy unanswered (see overdue).
  std::chrono::milliseconds answerWait{30000};
  // file-drop-v1: the desktop pixel of a place on the streamed picture (`track` names the output when there are several; nothing when the
  // place is not on the picture now), and the client's pointer put on hold while the drop needs it (Agent). Without the first, a drop fails.
  std::function<std::optional<POINT>(double x,double y,const std::string& track)> dropPoint;
  std::function<void(bool held)> holdPointer;
  // How long a drop waits for the PC's list before it is put down without one (a large folder is still being walked; Explorer waits for
  // it in the background), and how long the real files for a program other than Explorer may take to arrive.
  std::chrono::milliseconds dropListWait{3000},dropFilesWait{20000},dropUseWait{1000};
  // How late the connection's beginning may be for a drop that came with it (runDrop).
  std::chrono::milliseconds dropReadyWait{4000};
  std::function<ClipboardDropTarget(POINT)> dropTarget=clipboardDropTargetAt;
  std::function<clip::DropResult(IDataObject*,POINT,const clip::DropHooks&)> dropAt=[](IDataObject* data,POINT at,const clip::DropHooks& hooks){return clip::dropAt(data,at,hooks);};
};
class ClipboardWorker {
 public:
  using Send=std::function<void(const std::string&)>;
  using Check=std::function<bool()>;
  ClipboardWorker(std::string sessionId,Send send,Check check=clipboardDesktopReady,std::filesystem::path transferParent={},ClipboardWorkerAccess access={}):sessionId_(std::move(sessionId)),send_(std::move(send)),check_(std::move(check)),transferParent_(std::move(transferParent)),access_(std::move(access)),watch_([this]{return watchCheck();},[this](const std::string&,DWORD sequence){observedChange(sequence);},access_.watch){winCheck(wake_.value!=nullptr,"Clipboard wake event");
    // A published offer is an OLE data object: no window of ours owns the clipboard, so its sequence marks our own write.
    watch_.ownContent([this](DWORD sequence){const DWORD own=ownSequence_.load();return own!=0&&own==sequence;});
    // A change that was seen and not announced is recorded with its fixed reason (hostAction 253, stage changeSkipped).
    watch_.onSkip([this](uint32_t reason){note(ClipboardDiagnostic::changeSkipped,reason);});
    thread_=std::thread([this]{run();});servingThread_=std::thread([this]{serveFiles();});}
  ~ClipboardWorker(){stop();}
  void stop(){stopped_=true;ready_=false;watchWanted_=false;cancelled_=true;
    // A paste that is waiting inside a read must end now, or the worker thread cannot leave.
    for(auto& offer:liveOffers(true))offer->shutdown("clipboard_transport_closed");
    {std::lock_guard lock(mutex_);serves_.clear();serveCancelled_=true;}SetEvent(wake_.value);condition_.notify_all();
    stopDrops();for(auto* thread:{&servingThread_,&thread_})if(thread->joinable()){CancelSynchronousIo(thread->native_handle());thread->join();}}
  void message(const Json& value,uint64_t generation=0){
    const auto type=value.get("type").string(),id=value.get("requestId").string();
    // The channel's count of this connection's messages that reached the socket (ClipboardChannel, never from the relay): see waitRoom.
    if(type=="clipboard.flow"){const double sent=value.get("sent").number(-1);if(sent<0)return;
      {std::lock_guard lock(flowMutex_);flowGeneration_=generation;flowSent_=uint64_t(sent);}SetEvent(wake_.value);condition_.notify_all();return;}
    if(generation&&generation<pairGeneration_)return;
    // Data of a range this Host asked for (pullh-<n>) goes straight to the virtual files: the reader that waits for
    // it runs on the worker thread, so it must never queue behind that thread.
    if(clip::pullRequestId(id)&&id[4]=='h'&&type!="clipboard.pull"&&type!="clipboard.manifest"){if(!stopped_)try{pullIncoming(value);}catch(...){}return;}
    // The PC's clipboard changed: its offer is no longer served. What waits for it ends now (a render blocked on the worker thread must not
    // keep the worker from clearing the clipboard), and the worker clears the clipboard if the offer is still on it.
    // A newer copy is about to replace the clipboard: what is blocked waiting for the older offer's data ends first (it would keep the worker from publishing).
    if(type=="clipboard.offer"||type=="clipboard.begin")supersedeRenders();
    if(type=="clipboard.channel.closed"||(type=="clipboard.error"&&id.empty())){
      ready_=false;
      // A reader can block this STA worker waiting for its old peer. Wake it
      // before queueing teardown, which runs on that same worker.
      for(auto& offer:liveOffers(true))offer->shutdown("clipboard_transport_closed");
    }
    if(type=="clipboard.offer.withdraw"){
      if(stopped_)return;
      if(clip::dropRequestId(id)){retireDrop(id);return;}
      retireOffer(id);
      std::lock_guard lock(mutex_);if(!stopped_){queue_.push_back(queued(value,generation));condition_.notify_all();SetEvent(wake_.value);}
      return;
    }
    if(type=="clipboard.drop"){if(!stopped_)try{takeDrop(value,generation);}catch(...){}return;}
    if(type=="clipboard.grab.paths"){if(!stopped_)try{takeGrab(value,generation);}catch(...){}return;}
    // The files that were not dropped on the PC are nobody's any more.
    if(type=="clipboard.grab.end"){if(clip::grabRequestId(id)&&value.get("result").string()!="dropped")offers_.remove(id);return;}
    std::lock_guard lock(mutex_);
    if(stopped_)return;
    // What is still in flight for a pull this Host served (pullc-<n>) after it ended is dropped. In a pull queue the PC may also cancel
    // a pull that waits behind the one being served: it is skipped when its turn comes (one that already ended is never served again).
    if(clip::pullRequestId(id)&&id!=activeId_&&type!="clipboard.pull"&&type!="clipboard.manifest"){
      const bool over=type=="clipboard.cancel"||type=="clipboard.error";
      if(type=="clipboard.chunk.ack"&&id[4]=='c')serveAckAt_=Clock::now();  // (also for a file whose last piece went out long ago)
      if(id==servingId_){
        if(over){serveCancelled_=true;servePeerEnd_=type=="clipboard.error"?clipboardReasonCode(value.get("reason").string()):1000;}
        else if(serveAcks_.size()<2*pullQueueWindowUnits)serveAcks_.push_back(value);  // (at most one for each unit of the window)
        condition_.notify_all();return;}
      if(over&&std::erase_if(serves_,[&](const Serve& waiting){return waiting.request.get("requestId").string()==id;})){
        // (Taken out before the serving thread saw it: nothing else would call the requests that waited behind it.)
        if(serves_.empty()&&servingId_.empty())resumeSoon();
        return;}
      // (A list request waits in this Host's own queue too: its cancel is remembered without the relay's pull queue as well.)
      if((pullQueue_||deferred_)&&id[4]=='c'&&over){skippedPulls_.push_back(id);while(skippedPulls_.size()>16)skippedPulls_.pop_front();}
      return;
    }
    if(type=="clipboard.watch") {
      const auto* fields=std::get_if<Json::Object>(&value.value);
      if(!fields||fields->size()!=size_t(intent_?4:3)||value.get("sessionId").string()!=sessionId_||!std::holds_alternative<bool>(value.get("enabled").value))return;
      if(intent_){const auto epoch=value.get("watchEpoch").number(-1);if(epoch<1||epoch>0xffffffff||std::floor(epoch)!=epoch)return;
        if(value.get("enabled").boolean()){if(epoch<=double(requestedWatchEpoch_))return;requestedWatchEpoch_=uint32_t(epoch);}
        else if(epoch!=double(requestedWatchEpoch_))return;}
      // The listener is installed asynchronously. Record only the sequence
      // at admission, never the contents. A later request invalidates it.
      const bool enabled=value.get("enabled").boolean();
      if(!enabled)watchWanted_=false;
      if(queue_.size()<64){
        auto item=queued(value,generation);
        std::get<Json::Object>(item.value)["_watchSerial"].value=double(++watchSerial_);
        watchStartSequence_=0;
        if(enabled&&(textToLocal_||filesToLocal_)){
          try{if(check_())watchStartSequence_=access_.watch.sequence();}catch(...){}
        }
        queue_.push_back(std::move(item));
      }else if(!enabled)++watchSerial_;
      condition_.notify_all();SetEvent(wake_.value);return;
    }
    if(type=="clipboard.ready") {
      const bool valid=value.get("protocol").string()=="clipboard-v1"&&value.get("sessionId").string()==sessionId_;
      if(!valid)return;
      const auto& policy=value.get("clipboardPolicy");
      textToLocal_=valid&&policy.get("textToLocal").boolean();filesToLocal_=valid&&policy.get("filesToLocal").boolean();
      textToRemote_=valid&&policy.get("textToRemote").boolean();filesToRemote_=valid&&policy.get("filesToRemote").boolean();
      limits_=Limits{};const auto& offered=value.get("limits");
      // The scale revision (relay header X-Multitap-Clipboard-Scale): every number exactly the one both peers know, or the pair keeps limits v2.
      if(offered.get("scaleProfile").number(-1)==1&&offered.get("limitsProfile").number(-1)==2&&offered.get("formatsProfile").number(-1)==2&&offered.get("pullProfile").number(-1)==1&&offered.get("maxOffers").number(-1)==double(clip::maxLiveOffers)&&
         offered.get("chunkBytes").number(-1)==double(clip::formatsChunkBytes)&&offered.get("windowUnits").number(-1)==double(clip::SendWindow::defaultUnits)&&offered.get("windowBytes").number(-1)==double(clip::SendWindow::defaultBytes)&&
         offered.get("maxFiles").number(-1)==double(clip::maxEntries)&&offered.get("maxFileBytes").number(-1)==double(clip::scaleBytes)&&offered.get("maxTotalBytes").number(-1)==double(clip::scaleBytes)&&
         offered.get("maxTextBytes").number(-1)==double(clip::maxTextBytes)&&offered.get("maxTextUnits").number(-1)==double(clip::maxTextUnits)&&offered.get("maxEntries").number(-1)==double(clip::maxEntries)&&
         offered.get("maxDepth").number(-1)==double(clip::maxDepth)&&offered.get("maxPathChars").number(-1)==double(clip::maxPathChars)&&offered.get("maxRichBytes").number(-1)==double(clip::maxRichBytes)){
        limits_=Limits{clip::maxEntries,clip::scaleBytes,clip::scaleBytes,clip::maxTextBytes,clip::maxTextUnits,true,true,true};limits_.scale=true;limits_.maxEntries=clip::maxEntries;limits_.maxDepth=clip::maxDepth;limits_.maxPathChars=clip::maxPathChars;limits_.maxRichBytes=clip::maxRichBytes;
        if(offered.get("onPasteProfile").number(-1)==1&&offered.get("pushTextBytes").number(-1)==double(clip::pushTextBytes)&&offered.get("pushImageBytes").number(-1)==double(clip::pushImageBytes))limits_.onPaste=true;
      }else
      if(offered.get("limitsProfile").number(-1)==2){const double files=offered.get("maxFiles").number(-1),file=offered.get("maxFileBytes").number(-1),total=offered.get("maxTotalBytes").number(-1),textBytes=offered.get("maxTextBytes").number(-1),units=offered.get("maxTextUnits").number(-1);
        if(files>=1&&files<=double(clip::maxFiles)&&file>=0&&file<=double(clip::maxFileBytes)&&total>=file&&total<=double(clip::maxTotalBytes)&&textBytes>=0&&textBytes<=double(clip::maxTextBytes)&&units>=0&&units<=double(clip::maxTextUnits)){limits_=Limits{uint64_t(files),uint64_t(file),uint64_t(total),uint64_t(textBytes),uint64_t(units),true};
          // The formats profile (rich text, images, folder trees, sliding window) announces its own bounds; anything else keeps stop and wait.
          if(offered.get("formatsProfile").number(-1)==2&&offered.get("chunkBytes").number(-1)==double(clip::formatsChunkBytes)&&offered.get("maxEntries").number(-1)==10000&&offered.get("windowUnits").number(-1)==double(clip::SendWindow::defaultUnits)&&offered.get("windowBytes").number(-1)==double(clip::SendWindow::defaultBytes)){limits_.formats=true;
            // The paste-pull profile: files and folders are offered by manifest and pulled when pasted.
            if(offered.get("pullProfile").number(-1)==1&&offered.get("maxOffers").number(-1)==double(clip::maxLiveOffers))limits_.pull=true;}}}
      settled_=limits_.onPaste&&value.get("clipboardSync").boolean()&&value.get("clipboardSettled").string()=="text-image-250-v1";
      intent_=settled_&&value.get("clipboardIntent").string()=="text-image-pending-v1";
      // The relay's pull queue: four pulls per requester, served in order, 4 MiB windows.
      pullQueue_=limits_.onPaste&&value.get("clipboardPullQueue").string()=="pull-queue-4-v1";skippedPulls_.clear();waitingPulls_.clear();
      // Deferred manifest (like RDP): a copy that is not small is announced without its list, which is walked when a paste asks for it.
      deferred_=limits_.onPaste&&value.get("clipboardDeferred").string()=="manifest-on-paste-v1";
      // Files dropped on the picture (file-drop-v1): each is a deferred copy that is put down at a place instead of on the clipboard.
      drop_=deferred_&&value.get("clipboardDrop").string()=="file-drop-v1";
      // Files dragged out of the picture (file-drag-v1): asked for and read like a deferred copy, beside the ones on the clipboard.
      drag_=drop_&&value.get("clipboardDrag").string()=="file-drag-v1";
      requestedWatchEpoch_=0;++watchSerial_;watchWanted_=false;
      if(!activeId_.empty())cancelled_=true;endServes();SetEvent(wake_.value);
    }
    if(type=="clipboard.channel.closed"||(type=="clipboard.error"&&id.empty())){ready_=false;settled_=false;intent_=false;pullQueue_=false;deferred_=false;drop_=false;drag_=false;watchWanted_=false;cancelled_=true;endServes();waitingPulls_.clear();queue_.clear();acks_.clear();queue_.push_front(queued(value,generation));condition_.notify_all();SetEvent(wake_.value);return;}
    if(sequenceSync_&&!id.empty()&&id!=activeId_&&type!="clipboard.read"&&type!="clipboard.begin"&&type!="clipboard.offer"&&type!="clipboard.pull"&&type!="clipboard.manifest") {
      if(requestSequence_.inspect(id)==clip::RequestSequenceStatus::Retired)return;
      // A newer copy ends the older one still crossing (sync); a paste this Host serves (pullc-<n>: a file, a list) is the
      // receiver's own request and goes on while the PC's next copy waits its turn in the queue.
      if(!activeId_.empty()&&!clip::pullRequestId(activeId_))cancelled_=true;
    }
    if(type=="clipboard.chunk.ack"||type=="clipboard.item.ack"||(type=="clipboard.complete"&&sending_)){
      if(id==activeId_&&acks_.size()<64)acks_.push_back(value);
      else if(sequenceSync_&&requestSequence_.inspect(id)!=clip::RequestSequenceStatus::Retired){if(!activeId_.empty()&&!clip::pullRequestId(activeId_))cancelled_=true;if(queue_.size()<8)queue_.push_back(queued(value,generation));}
      condition_.notify_all();SetEvent(wake_.value);return;
    }
    if((type=="clipboard.cancel"||type=="clipboard.error")&&id==activeId_){cancelled_=true;peerEnd_=type=="clipboard.error"?clipboardReasonCode(value.get("reason").string()):1000;}
    if(queue_.size()>=64){cancelled_=true;condition_.notify_all();SetEvent(wake_.value);return;}
    queue_.push_back(queued(value,generation));condition_.notify_all();SetEvent(wake_.value);
  }
 private:
  std::string sessionId_;Send send_;Check check_;std::filesystem::path transferParent_;std::atomic<bool> stopped_{false},cancelled_{false};std::thread thread_;HWND owner_=nullptr;
  ClipboardWorkerAccess access_;
  std::atomic<uint64_t> pairGeneration_{0};
  // Flow of the channel's queue (waitRoom): messages emitted for a generation, and the channel's latest count of them sent.
  std::mutex flowMutex_;uint64_t flowGeneration_=0,flowSent_=0,emittedGeneration_=0,emitted_=0;
  static Json queued(const Json& value,uint64_t generation){auto copy=value;if(generation)std::get<Json::Object>(copy.value)["_channelGeneration"].value=double(generation);return copy;}
  // The size limits of this peer pair (clipboard.ready). Released relays send the
  // v1 numbers without limitsProfile; the extended profile also unlocks the newer
  // failure reasons. Written by message() under mutex_, read by the worker.
  struct Limits{uint64_t maxFiles=128,maxFileBytes=256ull*1024*1024,maxTotalBytes=512ull*1024*1024,maxTextBytes=131072,maxTextUnits=32768;bool extended=false,formats=false,pull=false;
    // The on-paste revision: a copy is silent (files and big content are offered, pulled when pasted); only small text and images are pushed.
    bool onPaste=false;
    // The formats profile bounds (released pairs: 10,000 entries, 32 levels, 160 characters, 8 MiB of HTML) and the scale revision.
    bool scale=false;size_t maxEntries=10000,maxDepth=32,maxPathChars=160,maxRichBytes=8*1024*1024;
    size_t chunkBytes()const{return formats?clip::formatsChunkBytes:32768;}
    clip::Bounds bounds()const{clip::Bounds value;value.tops=size_t(maxFiles);value.fileBytes=maxFileBytes;value.totalBytes=maxTotalBytes;value.textBytes=size_t(maxTextBytes);value.entries=maxEntries;value.depth=maxDepth;value.pathChars=maxPathChars;value.richBytes=maxRichBytes;return value;}};
  Limits limits_;
  Limits limits(){std::lock_guard lock(mutex_);return limits_;}
  std::atomic<bool> ready_{false},watchWanted_{false},textToLocal_{false},filesToLocal_{false},textToRemote_{false},filesToRemote_{false};
  std::atomic<bool> settled_{false};
  std::atomic<bool> intent_{false};
  // The relay's pull queue (clipboardPullQueue: pull-queue-4-v1): the PC may queue four pulls; this Host serves them in order.
  std::atomic<bool> pullQueue_{false};
  // The relay's deferred manifest (clipboardDeferred: manifest-on-paste-v1).
  std::atomic<bool> deferred_{false};
  // Dropped files (clipboardDrop: file-drop-v1): the drops of this connection, oldest first, and the threads that have not ended yet
  // (pullMutex_; none is added after `dropsOver_`). `dropping_`: one of them is inside a program's drop now, or about to be.
  // `dropLife_`: what outlasts this worker when a thread is left behind; its lock is taken before pullMutex_, and again by its holder.
  // Dragged files (clipboardDrag: file-drag-v1): the paths the service's helper reads out of a drag, as they come (message thread).
  std::atomic<bool> drag_{false};struct Grab{std::string id;std::vector<std::filesystem::path> paths;};Grab grab_;
  struct DropLife{std::recursive_mutex mutex;bool alive=true;};
  std::atomic<bool> drop_{false},dropping_{false};bool dropsOver_=false;std::vector<std::shared_ptr<ClipboardDrop>> drops_;std::vector<std::shared_ptr<ClipboardDropLane>> dropLanes_;
  std::shared_ptr<DropLife> dropLife_=std::make_shared<DropLife>();
  // Lists this Host asked the PC for (pullh-<n>, pullMutex_): the offer waiting for it and the pages received so far.
  struct ManifestIncoming{std::weak_ptr<clip::PullOffer> offer;std::string offerId;bool begun=false;size_t entries=0,files=0,tops=0;uint64_t bytes=0;std::vector<clip::Item> items;std::vector<int64_t> mtimes;};
  std::map<std::string,ManifestIncoming> manifestIn_;
  static constexpr size_t pullQueueWindowUnits=128;static constexpr uint64_t pullQueueWindowBytes=4ull*1024*1024;
  std::deque<std::string> skippedPulls_;  // mutex_: pulls the PC cancelled while they waited behind another
  // The files a paste on the PC reads (clipboard.pull) go out on a thread of their own: a large file holds up no copy of either side.
  // mutex_ guards all of it. `servingId_`: the one going out now; `servePeerEnd_` as peerEnd_.
  // The PC's requests are answered in the order asked for, files and lists alike (the relay takes data of the oldest one only, and
  // ends the channel otherwise). The lists are made on the worker's own thread, so a list waits in `waitingPulls_` until the files before
  // it are out (and until a copy that is arriving is), and what is asked for after it waits behind it. Only the worker's thread puts the
  // waiting ones back (resumePulls), before it takes its next request: put back by another thread while the worker is just taking a later
  // one, they would come after that one.
  struct Serve{Json request;uint64_t generation=0;};
  std::thread servingThread_;std::deque<Serve> serves_;std::deque<Json> serveAcks_;std::string servingId_;uint32_t servePeerEnd_=0;std::atomic<bool> serveCancelled_{false};
  void endServes(){serves_.clear();if(!servingId_.empty())serveCancelled_=true;condition_.notify_all();}  // caller holds mutex_
  std::deque<Json> waitingPulls_;bool resumeDue_=false;Clock::time_point serveAckAt_{};  // mutex_; `serveAckAt_`: the PC last took data of a file
  void resumeSoon(){resumeDue_=true;SetEvent(wake_.value);}  // any thread, holding mutex_
  void resumePulls(){resumeDue_=false;while(!waitingPulls_.empty()){queue_.push_front(std::move(waitingPulls_.back()));waitingPulls_.pop_back();}}  // the worker's thread, holding mutex_
  uint32_t watchEpoch_=0;
  uint32_t requestedWatchEpoch_=0; // submit mutex protects queued watch order.
  uint32_t watchSerial_=0; DWORD watchStartSequence_=0; // both under mutex_, never supplied by a peer
  std::optional<DWORD> intentSequence_;
  std::string intentKind_;
  clip::ChangeWatch watch_;
  WinHandle wake_{CreateEventW(nullptr,FALSE,FALSE,nullptr)};
  std::mutex mutex_;std::condition_variable condition_;std::deque<Json> queue_,acks_;std::string activeId_;bool sending_=false;
  bool sequenceConfigured_=false,sequenceSync_=false;clip::RequestSequence requestSequence_;
  std::set<std::string> used_;std::unique_ptr<clip::FileReceiver> receiver_;std::shared_ptr<clip::Storage> storage_;std::vector<uint8_t> text_;std::vector<uint64_t> sizes_;size_t index_=0;uint64_t offset_=0;bool textFormat_=false,published_=false;
  std::optional<DWORD> receiveSequence_;
  // Host diagnostics (hostAction 253, clipboard_diagnostic.hpp): direction, format, item count and size of the active transfer.
  bool diagActive_=false,diagSending_=false;uint32_t diagFormat_=0;uint64_t diagItems_=0,diagBytes_=0;
  // Read-time tree bound only, not the actual enumerated entry count. A read
  // can fail before noteBegin knows the content's format/count/bytes.
  uint32_t diagExpectedEntries_=0;
  // Set by message() when the peer cancelled (1000) or failed (its reason code) the active transfer while this thread is inside it.
  std::atomic<uint32_t> peerEnd_{0};
  // Formats profile: rich text, an image or a folder tree being received. A tree is described by
  // clipboard.entries pages first; the receiver is created once they are complete.
  std::unique_ptr<clip::Incoming> incoming_;std::string incomingFormat_;std::vector<clip::Item> pendingItems_;
  struct TreeStage{bool waiting=false;size_t entries=0,files=0,tops=0;uint64_t bytes=0;};TreeStage tree_;
  clip::AckPolicy ackPolicy_{false};
  // Paste-pull. Receiving an offer: `offerMode_` while its manifest arrives; the published virtual files (the newest is
  // current, an older one may still be pasting); the ranges they asked for, by pull id. Offering: the copies this
  // Host kept (latest two) and the file being served.
  bool offerMode_=false;std::vector<int64_t> pendingMtimes_;
  clip::OfferRegistry offers_;std::mutex pullMutex_;std::vector<std::shared_ptr<clip::PullOffer>> pullOffers_;std::shared_ptr<clip::PullOffer> currentOffer_;
  std::map<uint64_t,std::weak_ptr<clip::PullOffer>> rangeOffers_;std::map<uint64_t,std::string> pullIdOfRange_;std::map<std::string,uint64_t> rangeOfPullId_;uint64_t pullCounter_=0;
  // What the offers read here want of the PC and has not been asked for yet, in order (pullMutex_), and what was asked for and is not
  // over (its number, the offer): see sendAsks. `laneToldAt_`: when the last data was passed on as a sign of life.
  struct Ask{std::string offerId;std::shared_ptr<std::weak_ptr<clip::PullOffer>> offer;bool list=false;uint64_t range=0;size_t index=0;uint64_t offset=0;};
  std::deque<Ask> asks_;std::map<uint64_t,std::string> openPulls_;Clock::time_point laneToldAt_{};
  std::atomic<DWORD> ownSequence_{0};
  std::set<std::string> withdrawn_;  // offers the PC withdrew (pullMutex_): one withdrawn before it was published is retired as soon as it is
  std::atomic<bool> waitingNow_{false},waitingSent_{false};std::atomic<uint32_t> waitingCounter_{0};
  ClipboardOperationState pasteOperations_;  // pullMutex_: one read-wait flag and operation per published offer/generation
  void cancelReceive(){if(receiver_&&!published_)try{receiver_->cancel();}catch(...){}if(incoming_&&!published_)try{incoming_->cancel();}catch(...){}}
  // The content of the last completed read (sent to the client): names, sizes,
  // SHA-256 per item and the clipboard sequence it was read at. A client that
  // sends exactly this back while the clipboard is unchanged is echoing it.
  struct Sent{bool text=false;std::vector<std::wstring> names;std::vector<uint64_t> sizes;std::vector<std::string> digests;DWORD sequence=0;};
  std::optional<Sent> lastSent_;bool echo_=false;
  // Files being received: names/sizes and each verified SHA-256, in order.
  std::vector<clip::FileDescription> receiveExpected_;std::vector<std::string> receiveDigests_;
  // The clipboard still yields exactly the received content: text lives in
  // the clipboard (an unchanged sequence suffices); listed files are re-read.
  // The files on the clipboard now, for the receive checks; a clipboard this cannot read as files (virtual files, shell-only items) has none.
  std::vector<std::filesystem::path> currentFiles(){try{return access_.read(owner_,false,true).files;}catch(...){return {};}}
  bool holdsReceived(){if(textFormat_)return true;try{return clip::filesHoldContent(currentFiles(),receiveExpected_,receiveDigests_);}catch(...){return false;}}
  void require(bool value){if(!value)throw std::runtime_error("Invalid clipboard transfer");}
  // A transfer ends when the worker stops or the peer cancelled it; a locked screen or a secure desktop (UAC, Ctrl+Alt+Del) is its own
  // condition, so the peer is told "no interactive session" and the record carries its own cause (not a generic write failure).
  void current(){require(!stopped_&&!cancelled_);if(!check_())throw std::runtime_error("clipboard_desktop_unavailable");}
  // What a paste on the PC reads here was copied before, and a paste that has begun goes on to its end: a UAC prompt or Ctrl+Alt+Del,
  // which only covers the desktop for a while, does not end it. The lock screen and another person's session do.
  bool pasteOpen(){return check_()||access_.sessionOpen();}
  void reading(){require(!stopped_&&!cancelled_);if(!pasteOpen())throw std::runtime_error("clipboard_desktop_unavailable");}
  void permitted(bool sending,bool text){require(sending?(text?textToLocal_.load():filesToLocal_.load()):(text?textToRemote_.load():filesToRemote_.load()));}
  void emit(const std::string& message){emit(message,pairGeneration_.load());}
  void emit(const std::string& message,uint64_t generation){if(stopped_)throw std::runtime_error("Clipboard worker stopped");if(!ready_||generation!=pairGeneration_)return;
    std::string packet;const auto head="{\"type\":\"clip.packet\",\"sessionId\":"+jsonQuote(sessionId_)+",\"generation\":"+std::to_string(generation)+",\"payload\":";
    packet.reserve(head.size()+message.size()+1);packet+=head;packet+=message;packet+='}';send_(packet);
    std::lock_guard lock(flowMutex_);if(emittedGeneration_!=generation){emittedGeneration_=generation;emitted_=0;}++emitted_;}
  // A list's pages have no window: the next page goes out only while at most 96 messages of this worker still wait in the channel's
  // queue (which ends the channel beyond 192 messages or 12 MiB; the relay holds this side back while the receiver catches up). STA:
  // pumps meanwhile; the request's cancel and the session are honoured. No word from the channel for 60 s fails the request.
  void waitRoom(){
    auto heard=Clock::now();uint64_t lastSent=0;
    for(;;){
      {std::lock_guard lock(flowMutex_);const auto g=pairGeneration_.load();
        // (A count without a generation, a channel that does not tag its messages, is this connection's.)
        const uint64_t sent=flowGeneration_==g||flowGeneration_==0?flowSent_:0;
        if(emittedGeneration_!=g||emitted_<=sent+96)return;
        if(sent!=lastSent){lastSent=sent;heard=Clock::now();}}
      pump(20);reading();
      if(Clock::now()-heard>std::chrono::seconds(60))throw std::runtime_error("clipboard_timeout");
    }
  }
  // The same for a file (serving thread), which goes out beside a list or a copy: it leaves them the room they count on. Its own window
  // bounds it until the channel has told a count.
  bool crowded(){std::lock_guard lock(flowMutex_);const auto g=pairGeneration_.load();const bool told=flowSent_>0&&(flowGeneration_==g||flowGeneration_==0);
    return told&&emittedGeneration_==g&&emitted_>flowSent_+64;}
  std::string fields(const std::string& type,const std::string& id){return "{\"type\":"+jsonQuote(type)+",\"requestId\":"+jsonQuote(id);}
  // A data chunk, built once: base64 (A-Z a-z 0-9 + / =) needs no JSON escaping.
  std::string chunkMessage(const std::string& id,size_t index,uint64_t offset,const std::vector<uint8_t>& bytes){
    std::string out=fields("clipboard.chunk",id)+",\"index\":"+std::to_string(index)+",\"offset\":"+std::to_string(offset)+",\"data\":\"";
    out.reserve(out.size()+(bytes.size()+2)/3*4+2);clipboardAppendBase64(out,bytes.data(),bytes.size());out+="\"}";return out;
  }
  // Fixed reasons the relay accepts from a peer (server peerErrors). A read
  // that only met a transient busy clipboard, a folder or a file another
  // program holds is reported as such, not as a generic read failure.
  // The newer reasons (limits, disk full, locked file) go out only when the pair
  // negotiated the extended profile; a released relay would reject them, so the
  // closest released reason is sent instead.
  static const char* failureReason(const std::string& what,bool reading,bool extended=false,bool scale=false){
    if(what=="clipboard_desktop_unavailable")return "no_interactive_session";
    if(what=="clipboard_changed")return "clipboard_changed";
    if(what=="clipboard_busy")return "clipboard_busy";
    if(what=="clipboard_policy_denied")return "clipboard_policy_denied";
    if(what=="clipboard_disk_full")return extended?"clipboard_disk_full":"clipboard_write_failed";
    // The scale revision names the limit that was met (text, entries, depth, path, image); the relay would downgrade them for a peer without it.
    if(scale&&(what=="clipboard_path_too_long"||what=="clipboard_text_too_large"||what=="clipboard_entry_count_limit"||what=="clipboard_depth_limit"||what=="clipboard_image_too_large"))return what=="clipboard_path_too_long"?"clipboard_path_too_long":what=="clipboard_text_too_large"?"clipboard_text_too_large":what=="clipboard_entry_count_limit"?"clipboard_entry_count_limit":what=="clipboard_depth_limit"?"clipboard_depth_limit":"clipboard_image_too_large";
    if(what=="clipboard_text_too_large"||what=="clipboard_file_count_limit"||what=="clipboard_file_name_or_size_limit"||what=="clipboard_total_size_limit"||
       what=="clipboard_image_too_large"||what=="clipboard_entry_count_limit"||what=="clipboard_depth_limit"||what=="clipboard_path_too_long")return extended?"clipboard_limits_exceeded":(reading?"clipboard_read_failed":"clipboard_write_failed");
    if(!reading)return "clipboard_write_failed";
    if(what=="clipboard_file_locked")return extended?"clipboard_file_locked":"clipboard_file_unavailable";
    if(what=="unsupported_clipboard_format"||what=="clipboard_regular_files_only")return "unsupported_clipboard_format";
    if(what=="clipboard_selected_file_unavailable"||what=="clipboard_selected_file_changed")return "clipboard_file_unavailable";
    return "clipboard_read_failed";
  }
  // The reasons a pull may end with (the relay accepts the changed-file and expired-offer reasons for pull ids only). The lock screen
  // during a paste is the secure-desktop reason the PC shows as such, as for every other transfer.
  static const char* pullReason(const std::string& what){
    if(what=="clipboard_desktop_unavailable")return "no_interactive_session";
    if(what=="clipboard_selected_file_changed")return "clipboard_selected_file_changed";
    if(what=="clipboard_offer_expired")return "clipboard_offer_expired";
    if(what=="clipboard_file_locked")return "clipboard_file_locked";
    if(what=="clipboard_selected_file_unavailable")return "clipboard_file_unavailable";
    if(what=="clipboard_policy_denied")return "clipboard_policy_denied";
    return "clipboard_transfer_failed";
  }
  void error(const std::string& id,const char* reason){if(clipboardRequestId(id)&&!stopped_)try{emit(fields("clipboard.error",id)+",\"reason\":"+jsonQuote(reason)+'}');}catch(...) {}}
  // One fixed record for the service's journal (never content, names or exception text); a closed pipe is ignored.
  // win32: why a clipboard write or open failed (clip::writeFailureDetail: Win32 error in the low 16 bits, who held the clipboard,
  // retried after self-heal); 0 when no Windows call failed. Carried only by failures.
  void diagnostic(uint32_t stage,bool ok,uint32_t errorCode=0,uint32_t cause=0,bool pull=false,uint32_t win32=0){
    if(stopped_)return;
    const auto expected=!ok&&cause==clipboardCauseCode("clipboard_entry_count_limit")?diagExpectedEntries_:0;
    try{send_("{\"type\":\"clip.diag\",\"sessionId\":"+jsonQuote(sessionId_)+",\"stage\":"+std::to_string(stage)+",\"ok\":"+(ok?"true":"false")+",\"error\":"+std::to_string(errorCode)+",\"cause\":"+std::to_string(cause)+",\"win32\":"+std::to_string(win32)+",\"format\":"+std::to_string(pull?6u:diagFormat_)+",\"items\":"+std::to_string(pull?0ull:std::min<uint64_t>(diagItems_,65535))+",\"kib\":"+std::to_string(pull?0ull:std::min<uint64_t>(diagBytes_/1024,4294967295ull))+(expected?",\"expected\":"+std::to_string(expected):std::string())+'}');}catch(...){ }
  }
  // An observation of this VM's own clipboard (no transfer): stage, fixed reason, and the formats that were present.
  void note(uint32_t stage,uint32_t reason,uint32_t formats=0){
    if(stopped_)return;
    try{send_("{\"type\":\"clip.diag\",\"sessionId\":"+jsonQuote(sessionId_)+",\"stage\":"+std::to_string(stage)+",\"ok\":"+((stage==ClipboardDiagnostic::changeAnnounced||stage==ClipboardDiagnostic::changeSkipped)?"true":"false")+",\"error\":"+std::to_string(reason)+",\"cause\":0,\"format\":0,\"items\":"+std::to_string(formats)+",\"kib\":0}");}catch(...){ }
  }
  void noteBegin(bool sending,uint32_t format,uint64_t items,uint64_t bytes){diagActive_=true;diagSending_=sending;diagFormat_=format;diagItems_=items;diagBytes_=bytes;diagnostic(sending?ClipboardDiagnostic::sendBegin:ClipboardDiagnostic::receiveBegin,true);}
  void noteEnd(){if(!diagActive_)return;diagActive_=false;diagnostic(diagSending_?ClipboardDiagnostic::sendEnd:ClipboardDiagnostic::receiveEnd,true);}
  // A transfer (or pull) ended in failure: who failed and why. `reason` is what was or will be sent to the peer.
  void noteFailure(const Json& request,const char* what,const char* reason){
    const auto id=request.get("requestId").string();const bool pull=clip::pullRequestId(id);const auto type=request.get("type").string();
    // Only a transfer (or pull) is reported, not a stray packet that failed to parse.
    if(!diagActive_&&!pull&&type!="clipboard.read"&&type!="clipboard.begin"&&type!="clipboard.offer"){peerEnd_=0;return;}
    const uint32_t stage=pull?ClipboardDiagnostic::pullFailed:diagActive_?(diagSending_?ClipboardDiagnostic::sendFailed:ClipboardDiagnostic::receiveFailed):(request.get("type").string()=="clipboard.read"?ClipboardDiagnostic::sendFailed:ClipboardDiagnostic::receiveFailed);
    if(const uint32_t peer=peerEnd_.exchange(0)){diagnostic(peer==1000?ClipboardDiagnostic::peerCancelled:ClipboardDiagnostic::peerFailed,false,peer==1000?0:peer,clipboardCauseCode(what),pull);if(!pull)diagActive_=false;return;}
    diagnostic(stage,false,cancelled_?clipboardReasonCode("clipboard_cancelled"):clipboardReasonCode(reason),clipboardCauseCode(what),pull,clip::writeFailureDetail());if(!pull)diagActive_=false;
  }
  void clearDiagnostic(){diagActive_=false;diagSending_=false;diagFormat_=0;diagItems_=0;diagBytes_=0;diagExpectedEntries_=0;}
  void reset(){clearDiagnostic();peerEnd_=0;offerMode_=false;pendingMtimes_.clear();receiver_.reset();incoming_.reset();incomingFormat_.clear();pendingItems_.clear();tree_=TreeStage{};ackPolicy_=clip::AckPolicy(false);text_.clear();sizes_.clear();index_=0;offset_=0;textFormat_=false;published_=false;echo_=false;receiveExpected_.clear();receiveDigests_.clear();receiveSequence_.reset();std::lock_guard lock(mutex_);activeId_.clear();sending_=false;acks_.clear();cancelled_=false;
    resumePulls();}
  bool beginId(const std::string& id,bool sending){require(clipboardRequestId(id));std::lock_guard lock(mutex_);
    if(sequenceSync_&&id!=activeId_&&requestSequence_.inspect(id)==clip::RequestSequenceStatus::Retired)return false;
    require(activeId_.empty());
    if(sequenceSync_)require(requestSequence_.accept(id)==clip::RequestSequenceStatus::Accepted);
    else require(used_.size()<4096&&used_.insert(id).second);
    clearDiagnostic();
    activeId_=id;sending_=sending;acks_.clear();cancelled_=false;return true;
  }
  // The PC's answer took too long. A copy is announced behind the data of a file that is being pasted (up to 4 MiB): while that keeps
  // arriving the line is slow, not dead, and the time counts from its last piece (the relay counts the same way: carryServed), for at
  // most five minutes in all.
  bool overdue(Clock::time_point since){std::lock_guard lock(mutex_);return Clock::now()>=std::max(since,std::min(serveAckAt_,since+std::chrono::minutes(5)))+access_.answerWait;}
  Json wait(const std::string& type,const std::string& id,size_t index=0,uint64_t offset=0){
    const auto since=Clock::now();Json response;
    for(;;){current();permitted(true,textFormat_);{std::lock_guard lock(mutex_);if(!acks_.empty()){response=std::move(acks_.front());acks_.pop_front();break;}}
      require(!overdue(since));pump(100);
    }
    require(response.get("type").string()==type&&response.get("requestId").string()==id);if(type!="clipboard.complete")require(response.get("index").number(-1)==double(index));if(type=="clipboard.chunk.ack")require(response.get("offset").number(-1)==double(offset));return response;
  }
  std::string sendItem(const std::string& id,size_t index,const std::vector<uint8_t>& bytes){
    uint64_t offset=0;while(offset<bytes.size()){current();permitted(true,textFormat_);const size_t count=std::min<size_t>(32768,bytes.size()-size_t(offset));std::vector<uint8_t> chunk(bytes.begin()+offset,bytes.begin()+offset+count);emit(chunkMessage(id,index,offset,chunk));offset+=count;wait("clipboard.chunk.ack",id,index,offset);}
    const auto digest=clipboardDigest(bytes);
    emit(fields("clipboard.item.end",id)+",\"index\":"+std::to_string(index)+",\"sha256\":"+jsonQuote(digest)+'}');wait("clipboard.item.ack",id,index);
    return digest;
  }
  // Blocks (pumping messages) for the next acknowledgement of the active transfer.
  Json nextAck(){
    const auto since=Clock::now();
    for(;;){current();permitted(true,textFormat_);{std::lock_guard lock(mutex_);if(!acks_.empty()){auto response=std::move(acks_.front());acks_.pop_front();return response;}}require(!overdue(since));pump(100);}
  }
  void applyAck(clip::SendWindow& window,const std::string& id,const Json& ack){
    require(ack.get("requestId").string()==id);const auto type=ack.get("type").string();const double index=ack.get("index").number(-1);require(index>=0);
    if(type=="clipboard.chunk.ack"){const double offset=ack.get("offset").number(-1);require(offset>=0);window.ackChunk(size_t(index),uint64_t(offset));}
    else if(type=="clipboard.item.ack")window.ackItem(size_t(index));
    else throw std::runtime_error("Invalid clipboard transfer");
  }
  // Sends every item with up to a window of chunks / item ends unacknowledged; acknowledgements are cumulative.
  template<class SizeOf,class ReadChunk,class DigestOf>
  void streamWindowed(const std::string& id,size_t items,SizeOf sizeOf,ReadChunk readChunk,DigestOf digestOf,const Limits& L,std::vector<std::string>* digests=nullptr){
    clip::SendWindow window;
    const auto drain=[&]{for(;;){Json ack;{std::lock_guard lock(mutex_);if(acks_.empty())return;ack=std::move(acks_.front());acks_.pop_front();}applyAck(window,id,ack);}};
    for(size_t index=0;index<items;++index){
      const uint64_t size=sizeOf(index);
      for(uint64_t offset=0;offset<size;){
        current();permitted(true,textFormat_);drain();
        const size_t count=size_t(std::min<uint64_t>(L.chunkBytes(),size-offset));
        while(!window.canSend(count))applyAck(window,id,nextAck());
        const auto chunk=readChunk(index,offset,count);
        emit(chunkMessage(id,index,offset,chunk));
        offset+=count;window.sentChunk(index,offset,count);
      }
      const auto digest=digestOf(index);if(digests)digests->push_back(digest);
      while(window.units()>=clip::SendWindow::defaultUnits)applyAck(window,id,nextAck());
      emit(fields("clipboard.item.end",id)+",\"index\":"+std::to_string(index)+",\"sha256\":"+jsonQuote(digest)+'}');window.sentItemEnd(index);
    }
    while(!window.empty())applyAck(window,id,nextAck());
  }
  // Rich text, an image or a folder tree (formats profile): manifest, entries, data, commit.
  void sendOutgoing(const std::string& id,clip::Outgoing& out,const Limits& L){
    const std::string format=out.format();textFormat_=format=="richtext";permitted(true,textFormat_);noteBegin(true,clipboardFormatCode(format),out.dataCount(),out.totalBytes());
    std::string begin=fields("clipboard.begin",id)+",\"format\":"+jsonQuote(format);
    if(format=="tree"){
      begin+=",\"entries\":"+std::to_string(out.items().size())+",\"files\":"+std::to_string(out.dataCount())+",\"bytes\":"+std::to_string(out.totalBytes())+",\"tops\":"+std::to_string(out.tops())+",\"skipped\":"+std::to_string(out.skipped())+'}';emit(begin);
      size_t start=0;std::string page;size_t inPage=0;
      const auto flush=[&]{if(!inPage)return;emit(fields("clipboard.entries",id)+",\"start\":"+std::to_string(start)+",\"entries\":["+page+"]}");start+=inPage;page.clear();inPage=0;};
      for(const auto& item:out.items()){
        std::wstring wire=item.name;std::replace(wire.begin(),wire.end(),L'\\',L'/');
        if(inPage)page+=',';
        page+="{\"path\":"+jsonQuote(utf8(wire))+",\"kind\":"+jsonQuote(item.kind)+(item.kind=="file"?",\"size\":"+std::to_string(item.size):std::string())+",\"attrs\":"+std::to_string(item.attributes)+'}';
        if(++inPage>=200||page.size()>40000)flush();
      }
      flush();
    }else{
      begin+=",\"items\":[";bool first=true;
      for(const auto& item:out.items()){if(!first)begin+=',';first=false;begin+="{\"kind\":"+jsonQuote(item.kind)+",\"size\":"+std::to_string(item.size)+(item.kind=="png"?",\"width\":"+std::to_string(item.width)+",\"height\":"+std::to_string(item.height):std::string())+'}';}
      begin+="]}";emit(begin);
    }
    streamWindowed(id,out.dataCount(),[&](size_t i){return out.data(i).size;},[&](size_t i,uint64_t offset,size_t count){return out.read(i,offset,count);},[&](size_t i){return out.digest(i);},L);
    current();emit(fields("clipboard.commit",id)+'}');wait("clipboard.complete",id);noteEnd();
  }
  void read(const Json& request){
    const auto id=request.get("requestId").string();if(!beginId(id,true))return;const auto L=limits();diagExpectedEntries_=L.formats?uint32_t(L.maxEntries):0;current();require(textToLocal_||filesToLocal_);
    const auto* requestFields=std::get_if<Json::Object>(&request.value);
    const bool boundRead=requestFields&&(requestFields->count("expectedSequence")||requestFields->count("textImageOnly"));
    const bool textImageOnly=request.get("textImageOnly").boolean();
    std::optional<DWORD> expected;
    if(boundRead){
      require(settled_&&L.onPaste&&std::holds_alternative<bool>(request.get("textImageOnly").value)&&(textImageOnly||intent_)&&requestFields->count("expectedSequence")&&
        requestFields->size()==size_t((intent_?5:4)+requestFields->count("_channelGeneration")));
      if(intent_)require(watchWanted_&&request.get("watchEpoch").number(-1)==double(watchEpoch_)&&watchEpoch_>0);
      expected=DWORD(wholeNumber(request.get("expectedSequence"),0xffffffff));
      if(textImageOnly)clip::validateSettledSelection(*expected,access_.watch.sequence(),access_.formats());
      else if(access_.watch.sequence()!=*expected)throw std::runtime_error("clipboard_changed");
    }
    // Virtual files (zip contents, mail attachments) are staged under the private transfer parent, for pairs with the formats profile.
    clip::ReadOptions readOptions{textToLocal_.load(),filesToLocal_.load(),textToLocal_.load(),filesToLocal_.load(),true};readOptions.richBytes=L.maxRichBytes;
    if(expected){readOptions.expectedSequence=expected;readOptions.textImageOnly=textImageOnly;}
    if(L.formats&&!textImageOnly){clip::VirtualStageOptions stage;stage.parent=transferParent_.empty()?clipboardTransferParent():transferParent_;stage.bounds=L.bounds();
      // A pair that can ask for the list when something is pasted: only a small, quick copy is read now.
      if(L.pull&&L.onPaste&&deferred_)stage.eager=clip::VirtualStageOptions::Eager{clip::eagerManifestEntries,clip::eagerManifestBytes,clip::eagerVirtualTime,clip::eagerSmallVirtualTime};
      readOptions.virtualFiles=std::move(stage);}
    // Automatic sharing (a settled, sequence-bound read) skips a password manager's copy in the VM.
    if(boundRead&&!clip::ownDelayedContentIsCurrent()&&clip::sensitiveContentIsCurrent())throw std::runtime_error("clipboard_policy_denied");
    const auto snapshot=L.formats?access_.readFormats(owner_,readOptions):access_.read(owner_,textToLocal_,filesToLocal_);
    if(expected){if(textImageOnly)clip::validateSettledSelection(*expected,access_.watch.sequence(),access_.formats());if(snapshot.sequence!=*expected||access_.watch.sequence()!=*expected)throw std::runtime_error("clipboard_changed");if(textImageOnly&&(!snapshot.files.empty()||snapshot.staged))throw std::runtime_error("unsupported_clipboard_format");}
    // The paste-pull profile: a large copy of files and folders is offered by its manifest only; the peer pulls the bytes when pasted.
    // Deferred manifest: a copy of files that is not small is announced at once without walking it (like RDP); the list is walked when
    // a paste asks for it, which is also when virtual files (an archive's contents) are read, and when a copy that cannot be walked
    // says why. Small ones are already local and keep their walked offer.
    if(snapshot.virtualLater){sendDeferred(id,{},snapshot.sequence);lastSent_.reset();reset();return;}
    if(L.pull&&L.onPaste&&deferred_&&!snapshot.files.empty()&&!snapshot.staged&&!clip::treeFitsWithin(snapshot.files,L.bounds(),clip::eagerManifestEntries,clip::eagerManifestBytes)){
      sendDeferred(id,snapshot.files,snapshot.sequence);lastSent_.reset();reset();return;}
    clip::TreeScanControl control;control.ours=snapshot.staged!=nullptr;
    if(L.pull&&!snapshot.files.empty()){auto scan=clip::scanTree(snapshot.files,L.bounds(),control);if(clip::shouldOffer(scan,L.onPaste)){auto offer=clip::SourceOffer::fromScan(id,std::move(scan));offer->keepAlive(snapshot.staged);sendOffer(id,std::move(offer),L,snapshot.sequence);lastSent_.reset();reset();return;}
      // (an on-paste pair never pushes files: what cannot be offered is refused, as too long a path)
      if(L.onPaste)throw clip::PathTooLongError(scan.longestPath,clip::maxPasteChars);}
    // The on-paste revision: text, rich text and images above the push sizes are offered too (rendered when something pastes); small ones are pushed below, silently.
    if(L.onPaste)if(auto content=clip::SourceOffer::fromContent(id,snapshot,L.bounds(),true)){sendOffer(id,std::move(content),L,snapshot.sequence);lastSent_.reset();reset();return;}
    // Rich text, an image or a folder tree travel by the formats profile; plain text and flat file lists keep their existing path.
    if(L.formats)if(auto outgoing=clip::Outgoing::capture(snapshot,L.bounds())){sendOutgoing(id,*outgoing,L);lastSent_.reset();reset();return;}
    Sent sent;sent.sequence=snapshot.sequence;
    if(!snapshot.files.empty()){
      textFormat_=false;permitted(true,false);
      std::vector<clip::FileSource> sources;std::set<std::wstring> names;uint64_t total=0;std::string manifest="[";
      for(const auto& path:snapshot.files){
        // A folder is not a transferable file; say so instead of a generic read failure.
        DWORD attributes;{const clip::SelectionScope scope(control.ours);attributes=GetFileAttributesW(clip::longPath(path).c_str());}if(attributes!=INVALID_FILE_ATTRIBUTES&&(attributes&FILE_ATTRIBUTE_DIRECTORY))throw std::runtime_error("unsupported_clipboard_format");
        if(snapshot.files.size()>L.maxFiles)throw std::runtime_error("clipboard_file_count_limit");sources.emplace_back(path,control.ours);const auto& desc=sources.back().description();if(desc.size>L.maxFileBytes)throw std::runtime_error("clipboard_file_name_or_size_limit");if(desc.size>L.maxTotalBytes-total)throw std::runtime_error("clipboard_total_size_limit");total+=desc.size;auto folded=desc.name;CharUpperBuffW(folded.data(),DWORD(folded.size()));require(names.insert(folded).second);if(manifest.size()>1)manifest+=',';manifest+="{\"name\":"+jsonQuote(utf8(desc.name))+",\"size\":"+std::to_string(desc.size)+'}';sent.names.push_back(desc.name);sent.sizes.push_back(desc.size);}manifest+=']';require(manifest.size()<48000);
      noteBegin(true,2,sources.size(),total);
      emit(fields("clipboard.begin",id)+",\"format\":\"files\",\"files\":"+manifest+'}');
      if(L.formats)streamWindowed(id,sources.size(),[&](size_t i){return sources[i].description().size;},[&](size_t i,uint64_t,size_t n){return sources[i].next(n);},[&](size_t i){return sources[i].digest();},L,&sent.digests);
      else for(size_t index=0;index<sources.size();++index){auto& source=sources[index];while(source.position()<source.description().size){current();const auto offset=source.position();auto chunk=source.next(32768);emit(chunkMessage(id,index,offset,chunk));wait("clipboard.chunk.ack",id,index,source.position());}sent.digests.push_back(source.digest());emit(fields("clipboard.item.end",id)+",\"index\":"+std::to_string(index)+",\"sha256\":"+jsonQuote(sent.digests.back())+'}');wait("clipboard.item.ack",id,index);}
    }else if(snapshot.text){textFormat_=true;sent.text=true;permitted(true,true);const auto encoded=utf8(*snapshot.text);std::vector<uint8_t> bytes(encoded.begin(),encoded.end());if(bytes.size()>L.maxTextBytes||snapshot.text->size()>L.maxTextUnits)throw std::runtime_error("clipboard_text_too_large");sent.sizes.push_back(bytes.size());noteBegin(true,1,1,bytes.size());emit(fields("clipboard.begin",id)+",\"format\":\"text\",\"size\":"+std::to_string(bytes.size())+'}');if(L.formats)streamWindowed(id,1,[&](size_t){return uint64_t(bytes.size());},[&](size_t,uint64_t o,size_t n){return std::vector<uint8_t>(bytes.begin()+ptrdiff_t(o),bytes.begin()+ptrdiff_t(o+n));},[&](size_t){return clipboardDigest(bytes);},L,&sent.digests);else sent.digests.push_back(sendItem(id,0,bytes));}
    else{note(ClipboardDiagnostic::readEmpty,0,access_.formats());error(id,"clipboard_empty");reset();return;}
    current();emit(fields("clipboard.commit",id)+'}');wait("clipboard.complete",id);noteEnd();lastSent_=std::move(sent);reset();
  }
  // A deferred offer: only that files were copied. The copied paths (none for virtual files) and the clipboard sequence are kept for the
  // paste's list request.
  void sendDeferred(const std::string& id,const std::vector<std::filesystem::path>& files,DWORD sequence){
    textFormat_=false;permitted(true,false);noteBegin(true,6,0,0);
    if(files.empty())offers_.addVirtual(id,sequence);else offers_.addDeferred(id,files,sequence);  // kept before the peer can ask
    emit(fields("clipboard.offer",id)+",\"format\":\"tree\",\"deferred\":true}");
    current();wait("clipboard.complete",id);noteEnd();
  }
  // The reasons a list request may end with: the expired copy, the limit a walk met (an on-paste pair is a scale pair), and the usual
  // file and clipboard reasons.
  static const char* manifestReason(const std::string& what){
    if(what=="clipboard_offer_expired"||what=="clipboard_changed")return "clipboard_offer_expired";
    if(what=="clipboard_path_too_long"||what=="clipboard_entry_count_limit"||what=="clipboard_depth_limit")return what=="clipboard_path_too_long"?"clipboard_path_too_long":what=="clipboard_entry_count_limit"?"clipboard_entry_count_limit":"clipboard_depth_limit";
    if(what=="clipboard_file_count_limit"||what=="clipboard_file_name_or_size_limit"||what=="clipboard_total_size_limit")return "clipboard_limits_exceeded";
    if(what=="clipboard_file_locked")return "clipboard_file_locked";
    if(what=="clipboard_disk_full")return "clipboard_disk_full";
    if(what=="clipboard_busy")return "clipboard_busy";
    if(what=="clipboard_desktop_unavailable")return "no_interactive_session";
    if(what=="clipboard_policy_denied")return "clipboard_policy_denied";
    if(what=="unsupported_clipboard_format")return "unsupported_clipboard_format";  // only links, or a whole drive
    if(what=="clipboard_selected_file_unavailable"||what=="clipboard_selected_file_changed"||what=="clipboard_empty")return "clipboard_file_unavailable";
    return "clipboard_transfer_failed";
  }
  // A paste on the PC asks for the list of a deferred copy (clipboard.manifest from the PC): the copy must still be the one selected
  // (the same clipboard sequence, or the clipboard naming the same paths), then it is walked here, with progress and the PC's cancel
  // honoured, and the walked offer takes the copy's place, already pasting. The answer is clipboard.manifest.begin and the entries.
  void serveManifest(const Json& request){
    const auto id=request.get("requestId").string();require(clip::pullRequestId(id)&&id[4]=='c'&&limits().pull&&deferred_);
    const auto* fieldsOf=std::get_if<Json::Object>(&request.value);require(fieldsOf&&fieldsOf->size()==3+fieldsOf->count("_channelGeneration"));
    const auto offerId=request.get("offerId").string();require(clipboardRequestId(offerId));
    const auto stub=offers_.deferred(offerId);
    // Files dragged out of the picture never were on the clipboard: they stay as long as they are kept.
    const auto selected=[&]{return stub&&(stub->dropped||access_.watch.sequence()==stub->sequence||(!stub->virtualFiles()&&clip::sameSelection(currentFiles(),stub->selection)));};
    // Files and folders are named by their paths: a paste that began while they were selected stays one after a newer copy, also while its
    // list waits its turn. (Virtual files can only be read while they are on the clipboard.)
    const auto wanted=[&]{return selected()||(stub&&!stub->virtualFiles()&&offers_.pasting(offerId));};
    bool waits=false;
    {std::lock_guard lock(mutex_);
      if(const auto found=std::find(skippedPulls_.begin(),skippedPulls_.end(),id);found!=skippedPulls_.end()){skippedPulls_.erase(found);return;}
      if(!activeId_.empty()||!waitingPulls_.empty()||!serves_.empty()||!servingId_.empty()){require(waitingPulls_.size()<64);waitingPulls_.push_back(request);waits=true;}
      else{activeId_=id;sending_=true;acks_.clear();cancelled_=false;}}
    if(waits){if(wanted())offers_.listing(offerId);return;}
    reading();const auto L=limits();textFormat_=false;
    if(!filesToLocal_.load())throw std::runtime_error("clipboard_policy_denied");
    if(!stub)throw std::runtime_error("clipboard_offer_expired");
    // Asked again for a copy already walked (the first answer was cut off or refused): the same list, without walking again. A list
    // being pasted stays served although the clipboard changed meanwhile (pasteHold), as its files are.
    if(stub->listed&&(offers_.pasting(offerId)||selected())){
      offers_.listing(offerId);serveListed(id,offerId,*stub->listed);return;}
    if(!wanted())throw std::runtime_error("clipboard_offer_expired");
    // The request is a paste: a copy made in the VM while this walk runs does not drop it.
    if(!offers_.listing(offerId))throw std::runtime_error("clipboard_offer_expired");
    auto last=Clock::now();
    const auto alive=[&](size_t entries){
      // Every step of the walk (256 entries, a folder's end) lets Explorer's calls into this STA and the PC's cancel through; the
      // progress message (and the session check) once a second.
      pump(0);require(!stopped_&&!cancelled_);
      const auto now=Clock::now();if(now-last<clip::manifestProgressEvery)return;last=now;
      reading();if(!filesToLocal_.load())throw std::runtime_error("clipboard_policy_denied");
      offers_.listing(offerId);  // a reading longer than OfferRegistry::pasteHold is still this paste
      emit(fields("clipboard.manifest.progress",id)+",\"entries\":"+std::to_string(entries)+'}');
    };
    std::shared_ptr<clip::SourceOffer> offer;
    if(stub->virtualFiles())offer=clip::stageDeferred(offerId,*stub,transferParent_.empty()?clipboardTransferParent():transferParent_,L.bounds(),[&](size_t items,uint64_t){alive(items);},access_.stageVirtual);
    else{
      clip::TreeScanControl control;control.progress=alive;
      auto scan=clip::scanTree(stub->selection,L.bounds(),control);
      if(!clip::shouldOffer(scan,true))throw clip::PathTooLongError(scan.longestPath,clip::maxPasteChars);
      // Recording every entry's identity follows the walk: the count shown stays the number walked while it runs.
      const size_t walked=scan.entries.size();
      offer=clip::SourceOffer::fromScan(offerId,std::move(scan),[&](size_t){alive(walked);});
    }
    reading();
    if(!filesToLocal_.load())throw std::runtime_error("clipboard_policy_denied");
    if(!offers_.materialize(offerId,offer))throw std::runtime_error("clipboard_offer_expired");
    const auto kept=offers_.deferred(offerId);
    serveListed(id,offerId,kept&&kept->listed?*kept->listed:*offer);
  }
  // The answer to a list request from the walked offer: the counts, then the entry pages.
  void serveListed(const std::string& id,const std::string& offerId,const clip::SourceOffer& offer){
    noteBegin(true,6,offer.fileCount(),offer.totalBytes());
    emit(fields("clipboard.manifest.begin",id)+",\"offerId\":"+jsonQuote(offerId)+",\"entries\":"+std::to_string(offer.items().size())+",\"files\":"+std::to_string(offer.fileCount())+",\"bytes\":"+std::to_string(offer.totalBytes())+",\"tops\":"+std::to_string(offer.tops())+",\"skipped\":"+std::to_string(offer.skipped())+'}');
    sendEntryPages(id,offer);
    noteEnd();reset();
  }
  // The entries of an offer in clipboard.entries pages (at most 200 entries or 40,000 characters each), with write times.
  void sendEntryPages(const std::string& id,const clip::SourceOffer& offer){
    size_t start=0;std::string page;size_t inPage=0;
    const auto flush=[&]{if(!inPage)return;reading();waitRoom();emit(fields("clipboard.entries",id)+",\"start\":"+std::to_string(start)+",\"entries\":["+page+"]}");start+=inPage;page.clear();inPage=0;};
    for(size_t at=0;at<offer.items().size();++at){
      const auto& item=offer.items()[at];std::wstring wire=item.name;std::replace(wire.begin(),wire.end(),L'\\',L'/');
      if(inPage)page+=',';
      page+="{\"path\":"+jsonQuote(utf8(wire))+",\"kind\":"+jsonQuote(item.kind)+(item.kind=="file"?",\"size\":"+std::to_string(item.size):std::string())+",\"attrs\":"+std::to_string(item.attributes)+",\"mtime\":"+std::to_string(offer.mtimeMs(at))+'}';
      if(++inPage>=200||page.size()>40000)flush();
    }
    flush();
  }
  uint64_t wholeNumber(const Json& value,uint64_t maximum){const double number=value.number(-1);require(number>=0&&std::floor(number)==number&&number<=double(maximum));return uint64_t(number);}
  void startIncoming(const std::string& format,std::vector<clip::Item> items,const Limits& L){
    if(!storage_)storage_=std::make_shared<clip::Storage>(transferParent_.empty()?clipboardTransferParent():transferParent_);
    sizes_.clear();for(const auto& item:items)if(item.kind!="dir")sizes_.push_back(item.size);
    incoming_=std::make_unique<clip::Incoming>(format,std::move(items),storage_->parent(),storage_.get(),currentFiles(),L.bounds());incomingFormat_=format;
  }
  void beginFormats(const Json& value,const std::string& format,const Limits& L){
    if(format=="tree"){
      tree_=TreeStage{true,size_t(wholeNumber(value.get("entries"),L.maxEntries)),size_t(wholeNumber(value.get("files"),L.maxEntries)),size_t(wholeNumber(value.get("tops"),L.maxFiles)),wholeNumber(value.get("bytes"),L.maxTotalBytes)};
      wholeNumber(value.get("skipped"),L.maxEntries);
      require(tree_.entries>=1&&tree_.tops>=1&&tree_.files<=tree_.entries);pendingItems_.clear();noteBegin(false,offerMode_?6:5,tree_.files,tree_.bytes);return;
    }
    const auto* values=std::get_if<Json::Array>(&value.get("items").value);require(values&&!values->empty()&&values->size()<=3);
    std::vector<clip::Item> items;
    for(const auto& entry:*values){clip::Item item;item.kind=entry.get("kind").string();item.size=wholeNumber(entry.get("size"),format=="image"?clip::maxImageBytes:std::max<uint64_t>(L.maxRichBytes,L.maxTextBytes));
      if(format=="image"){item.width=uint32_t(wholeNumber(entry.get("width"),65535));item.height=uint32_t(wholeNumber(entry.get("height"),65535));}
      items.push_back(std::move(item));}
    uint64_t bytes=0;for(const auto& item:items)bytes+=item.size;noteBegin(false,clipboardFormatCode(format),items.size(),bytes);
    startIncoming(format,std::move(items),L);
  }
  void receiveEntries(const Json& value){
    const auto L=limits();require(tree_.waiting&&!incoming_&&L.formats);
    require(wholeNumber(value.get("start"),L.maxEntries)==pendingItems_.size());
    const auto* values=std::get_if<Json::Array>(&value.get("entries").value);require(values&&!values->empty()&&values->size()<=256&&pendingItems_.size()+values->size()<=tree_.entries);
    for(const auto& entry:*values){
      clip::Item item;item.kind=entry.get("kind").string();require(item.kind=="file"||item.kind=="dir");
      item.name=clip::treePathFromWire(wide(entry.get("path").string()),L.maxPathChars,L.maxDepth);
      // Explorer cannot paste a relative path of 260 or more characters into any folder: refuse before anything is received.
      if(item.name.size()>clip::maxPasteChars)throw clip::PathTooLongError(item.name.size(),clip::maxPasteChars);
      item.size=item.kind=="file"?wholeNumber(entry.get("size"),L.maxFileBytes):0;
      item.attributes=DWORD(wholeNumber(entry.get("attrs"),0x27))&0x27;
      if(offerMode_)pendingMtimes_.push_back(int64_t(wholeNumber(entry.get("mtime"),253402300799999ull)));
      pendingItems_.push_back(std::move(item));
    }
    if(pendingItems_.size()<tree_.entries)return;
    size_t files=0,tops=0;uint64_t bytes=0;for(const auto& item:pendingItems_){if(item.kind=="file"){++files;bytes+=item.size;}if(item.name.find(L'\\')==std::wstring::npos)++tops;}
    require(files==tree_.files&&bytes==tree_.bytes&&tops==tree_.tops);
    tree_.waiting=false;if(offerMode_){publishOffer(L);return;}startIncoming("tree",std::move(pendingItems_),L);pendingItems_.clear();
  }
  // ---- Paste-pull -------------------------------------------------------------------------------
  // Offering: the manifest crosses (clipboard.offer + clipboard.entries pages with write times) and the answer
  // is the peer's clipboard.complete once it has published the virtual files. The bytes follow only as pulls.
  void sendOffer(const std::string& id,std::unique_ptr<clip::SourceOffer> offered,const Limits& L,DWORD sequence){
    std::shared_ptr<clip::SourceOffer> offer(std::move(offered));const bool tree=offer->format()=="tree";
    textFormat_=offer->format()=="text"||offer->format()=="richtext";permitted(true,textFormat_);
    noteBegin(true,6,offer->fileCount(),offer->totalBytes());
    offers_.add(offer,L.onPaste?std::optional<DWORD>(sequence):std::nullopt);  // kept before the peer can ask
    if(!tree){
      // Text, rich text or an image (on-paste revision): the manifest is the whole offer, items are pulled by index.
      std::string manifest=fields("clipboard.offer",id)+",\"format\":"+jsonQuote(offer->format());
      if(offer->format()=="text")manifest+=",\"size\":"+std::to_string(offer->items()[0].size)+'}';
      else{manifest+=",\"items\":[";bool first=true;for(const auto& item:offer->items()){if(!first)manifest+=',';first=false;manifest+="{\"kind\":"+jsonQuote(item.kind)+",\"size\":"+std::to_string(item.size)+(item.kind=="png"?",\"width\":"+std::to_string(item.width)+",\"height\":"+std::to_string(item.height):std::string())+'}';}manifest+="]}";}
      emit(manifest);current();wait("clipboard.complete",id);noteEnd();return;
    }
    emit(fields("clipboard.offer",id)+",\"format\":\"tree\",\"entries\":"+std::to_string(offer->items().size())+",\"files\":"+std::to_string(offer->fileCount())+",\"bytes\":"+std::to_string(offer->totalBytes())+",\"tops\":"+std::to_string(offer->tops())+",\"skipped\":"+std::to_string(offer->skipped())+'}');
    size_t start=0;std::string page;size_t inPage=0;
    const auto flush=[&]{if(!inPage)return;emit(fields("clipboard.entries",id)+",\"start\":"+std::to_string(start)+",\"entries\":["+page+"]}");start+=inPage;page.clear();inPage=0;};
    for(size_t at=0;at<offer->items().size();++at){
      const auto& item=offer->items()[at];std::wstring wire=item.name;std::replace(wire.begin(),wire.end(),L'\\',L'/');
      if(inPage)page+=',';
      page+="{\"path\":"+jsonQuote(utf8(wire))+",\"kind\":"+jsonQuote(item.kind)+(item.kind=="file"?",\"size\":"+std::to_string(item.size):std::string())+",\"attrs\":"+std::to_string(item.attributes)+",\"mtime\":"+std::to_string(offer->mtimeMs(at))+'}';
      if(++inPage>=200||page.size()>40000)flush();
    }
    flush();current();wait("clipboard.complete",id);noteEnd();
  }
  // A pull (clipboard.pull from the peer's paste): it waits its turn for the serving thread (serveFiles).
  void queueServe(const Json& request){
    const auto id=request.get("requestId").string();require(clip::pullRequestId(id)&&id[4]=='c'&&limits().pull);
    // A pull queue: the PC cancelled this pull while it waited (the relay has retired it; nothing is sent for it).
    const auto skipped=[&]{const auto found=std::find(skippedPulls_.begin(),skippedPulls_.end(),id);if(found==skippedPulls_.end())return false;skippedPulls_.erase(found);return true;};
    {std::lock_guard lock(mutex_);if(skipped())return;}
    // Whether the copy is still the one selected is settled here, not at its turn: this thread may read the clipboard, and a copy made
    // in the VM while the file waits behind others does not end its paste.
    offers_.admit(request.get("offerId").string(),access_.watch.sequence,[this]{return currentFiles();});
    std::lock_guard lock(mutex_);if(skipped())return;
    if(!waitingPulls_.empty()){require(waitingPulls_.size()<64);waitingPulls_.push_back(request);return;}
    require(serves_.size()<64);serves_.push_back({request,pairGeneration_});condition_.notify_all();
  }
  void serveFiles(){
    for(;;){
      Serve serve;
      {std::unique_lock lock(mutex_);condition_.wait(lock,[&]{return stopped_||!serves_.empty();});if(stopped_)return;
        serve=std::move(serves_.front());serves_.pop_front();servingId_=serve.request.get("requestId").string();serveAcks_.clear();servePeerEnd_=0;serveCancelled_=false;}
      try{clip::clearWriteFailure();serveFile(serve);}catch(const std::exception& failure){serveFailed(serve,failure.what());}catch(...){serveFailed(serve,"");}
      std::lock_guard lock(mutex_);servingId_.clear();serveAcks_.clear();if(serves_.empty())resumeSoon();
    }
  }
  void serveFailed(const Serve& serve,const std::string& what){
    const auto id=serve.request.get("requestId").string();const char* reason=pullReason(what);uint32_t peer=0;{std::lock_guard lock(mutex_);peer=servePeerEnd_;}
    if(peer)diagnostic(peer==1000?ClipboardDiagnostic::peerCancelled:ClipboardDiagnostic::peerFailed,false,peer==1000?0:peer,clipboardCauseCode(what),true);
    else diagnostic(ClipboardDiagnostic::pullFailed,false,clipboardReasonCode(serveCancelled_?"clipboard_cancelled":reason),clipboardCauseCode(what),true,clip::writeFailureDetail());
    if(!serveCancelled_&&!stopped_)try{emit(fields("clipboard.error",id)+",\"reason\":"+jsonQuote(reason)+'}',serve.generation);}catch(...){}
  }
  // Serving a pull: one file from an offset, windowed, hashed as it is read. The
  // pull ends at the item end; acknowledgements that arrive later are dropped. A file that changed since the copy
  // fails this pull with clipboard_selected_file_changed. A paused paste may leave the window unacknowledged for a long
  // time, so the idle wait is the relay's own (15 minutes). (Serving thread: no window, no message loop.)
  void serveFile(const Serve& serve){
    const auto& request=serve.request;const auto id=request.get("requestId").string();const auto L=limits();bool text=false;
    auto heldAt=Clock::now();
    const auto going=[&]{
      require(!stopped_&&!serveCancelled_);if(!pasteOpen())throw std::runtime_error("clipboard_desktop_unavailable");permitted(true,text);
      // What waits behind this file is still being pasted, however long this one takes.
      const auto now=Clock::now();if(now-heldAt<std::chrono::seconds(1))return;heldAt=now;
      std::vector<std::string> waiting;{std::lock_guard lock(mutex_);for(const auto& next:serves_)waiting.push_back(next.request.get("offerId").string());for(const auto& next:waitingPulls_)waiting.push_back(next.get("offerId").string());}
      for(const auto& copy:waiting)offers_.hold(copy);};
    const auto index=size_t(wholeNumber(request.get("index"),clip::maxEntries)),offset=wholeNumber(request.get("offset"),clip::scaleBytes);
    const auto offer=offers_.find(request.get("offerId").string());if(!offer)throw std::runtime_error("clipboard_offer_expired");
    text=offer->format()=="text"||offer->format()=="richtext";going();
    const auto reader=offers_.openCurrent(offer->id(),index,offset,access_.watch.sequence);  // (the copied paths were compared in queueServe)
    // A pull queue's window is 4 MiB / 128 units (the relay enforces the same); a released pair keeps 1 MiB / 32.
    clip::SendWindow window=pullQueue_?clip::SendWindow(pullQueueWindowUnits,pullQueueWindowBytes):clip::SendWindow();
    // Applies the acknowledgements that are there; `wait`: until there is one.
    const auto acknowledged=[&](bool wait){
      const auto deadline=Clock::now()+std::chrono::minutes(15);
      for(;;){
        std::deque<Json> acks;
        {std::unique_lock lock(mutex_);if(wait)condition_.wait_for(lock,std::chrono::milliseconds(100),[&]{return stopped_||serveCancelled_||!serveAcks_.empty();});acks.swap(serveAcks_);}
        for(const auto& ack:acks)applyAck(window,id,ack);
        if(!wait||!acks.empty())return;
        going();require(Clock::now()<deadline);
      }
    };
    while(reader->position()<reader->size()){
      // A new copy that no paste is reading retires its offer; this one is read, so only a withdrawal ends it here.
      if(L.onPaste&&!offers_.find(offer->id()))throw std::runtime_error("clipboard_offer_expired");
      offers_.served(offer->id());  // a long file keeps its paste going (OfferRegistry::pasteHold)
      going();acknowledged(false);
      const size_t count=size_t(std::min<uint64_t>(L.chunkBytes(),reader->size()-reader->position()));
      while(!window.canSend(count))acknowledged(true);
      for(const auto deadline=Clock::now()+std::chrono::minutes(15);crowded();going(),acknowledged(false)){
        require(Clock::now()<deadline);
        std::unique_lock lock(mutex_);condition_.wait_for(lock,std::chrono::milliseconds(20),[&]{return stopped_||serveCancelled_;});
      }
      const uint64_t at=reader->position();const auto chunk=reader->next(count);
      emit(chunkMessage(id,index,at,chunk),serve.generation);
      window.sentChunk(index,reader->position(),chunk.size());
    }
    const auto digest=reader->digest();going();
    // The item end needs a free unit of this pull's own window (128 in a pull queue), not of the released 32-unit window.
    while(!window.canSendItemEnd())acknowledged(true);
    emit(fields("clipboard.item.end",id)+",\"index\":"+std::to_string(index)+",\"sha256\":"+jsonQuote(digest)+'}',serve.generation);
    offers_.served(offer->id());  // the hold counts from the end of the last file
  }
  // Receiving: the peer's offer. Entries (with write times) are collected like a folder tree, then the virtual files are
  // published; nothing is read from the peer until something pastes. An offer of text, rich text or an image (on-paste revision)
  // is complete with its manifest and published at once as a data object that renders the formats when asked.
  void receiveOffer(const Json& value){
    const auto id=value.get("requestId").string();if(!beginId(id,false))return;const auto L=limits();current();
    const auto format=value.get("format").string();
    require(L.pull&&L.formats&&(format=="tree"||(L.onPaste&&(format=="text"||format=="richtext"||format=="image"))));receiveSequence_=access_.watch.sequence();
    textFormat_=format=="text"||format=="richtext";permitted(false,textFormat_);echo_=false;offerMode_=true;pendingMtimes_.clear();
    // A deferred copy (manifest-on-paste-v1): published at once without a list; the first paste asks the PC for it.
    if(value.get("deferred").boolean()){
      const auto* fieldsOf=std::get_if<Json::Object>(&value.value);
      require(L.onPaste&&deferred_&&format=="tree"&&fieldsOf&&fieldsOf->size()==4+fieldsOf->count("_channelGeneration"));
      noteBegin(false,6,0,0);publishOffer(L,"deferred");return;
    }
    if(format=="tree"){beginFormats(value,"tree",L);return;}
    std::vector<clip::Item> items;
    if(format=="text"){clip::Item item;item.kind="text";item.size=wholeNumber(value.get("size"),L.maxTextBytes);items.push_back(std::move(item));}
    else{
      const auto* values=std::get_if<Json::Array>(&value.get("items").value);require(values&&!values->empty()&&values->size()<=2);
      for(const auto& entry:*values){clip::Item item;item.kind=entry.get("kind").string();item.size=wholeNumber(entry.get("size"),format=="image"?clip::maxImageBytes:std::max<uint64_t>(L.maxRichBytes,L.maxTextBytes));
        if(format=="image"){item.width=uint32_t(wholeNumber(entry.get("width"),65535));item.height=uint32_t(wholeNumber(entry.get("height"),65535));}
        items.push_back(std::move(item));}
    }
    uint64_t bytes=0;for(const auto& item:items)bytes+=item.size;noteBegin(false,6,items.size(),bytes);
    publishOffer(L,format,std::move(items));
  }
  // The hooks of a published offer: what a reader needs from the PC becomes a clipboard.pull, the platform's cancel and consumption notices
  // become clipboard.cancel / clipboard.chunk.ack, and (on-paste revision) a reader that waits is reported as a waiting paste.
  // `life`: given for a drop, whose thread may outlast this worker (stopDrops): nothing of the worker is touched then.
  clip::PullHooks offerHooks(const std::shared_ptr<std::weak_ptr<clip::PullOffer>>& holder,const Limits& L,const std::shared_ptr<DropLife>& life={}){
    clip::PullHooks hooks;const auto generation=pairGeneration_.load();
    const auto living=[life](auto hook){return [life,hook](auto... values){if(!life){hook(values...);return;}std::lock_guard lock(life->mutex);if(life->alive)hook(values...);};};
    hooks.request=living([this,holder,generation](uint64_t range,const std::string& offerId,size_t index,uint64_t offset){
      bool refused=false;
      {std::lock_guard lock(pullMutex_);if(!ready_||generation!=pairGeneration_)refused=true;else{pasteOperations_.request(offerId,generation);syncPasteWaiting(generation);asks_.push_back({offerId,holder,false,range,index,offset});sendAsks();}}
      if(refused)if(auto offer=holder->lock())offer->fail(range,"clipboard_transport_closed");
    });
    hooks.cancel=living([this,generation](uint64_t range){
      std::lock_guard lock(pullMutex_);if(!ready_||generation!=pairGeneration_)return;
      // Not asked for yet: the PC never hears of it.
      if(const auto waits=std::find_if(asks_.begin(),asks_.end(),[&](const Ask& ask){return !ask.list&&ask.range==range;});waits!=asks_.end()){asks_.erase(waits);return;}
      const auto found=pullIdOfRange_.find(range);if(found==pullIdOfRange_.end())return;const auto pull=found->second;pullIdOfRange_.erase(found);rangeOfPullId_.erase(pull);rangeOffers_.erase(range);
      try{emit(fields("clipboard.cancel",pull)+'}',generation);}catch(...){}
      pullOver(pull);
    });
    hooks.ackChunk=living([this,generation](uint64_t range,size_t index,uint64_t end){
      std::string pull;{std::lock_guard lock(pullMutex_);if(!ready_||generation!=pairGeneration_)return;const auto found=pullIdOfRange_.find(range);if(found==pullIdOfRange_.end())return;pull=found->second;}
      emit(fields("clipboard.chunk.ack",pull)+",\"index\":"+std::to_string(index)+",\"offset\":"+std::to_string(end)+'}',generation);
    });
    // A deferred offer's list: a clipboard.manifest of its own pull id; the answer is routed back by that id (pullIncoming).
    hooks.manifest=living([this,holder,generation](const std::string& offerId){
      bool refused=false;
      {std::lock_guard lock(pullMutex_);if(!ready_||generation!=pairGeneration_)refused=true;else{pasteOperations_.request(offerId,generation);syncPasteWaiting(generation);
        for(auto at=manifestIn_.begin();at!=manifestIn_.end();){if(at->second.offerId!=offerId){++at;continue;}openPulls_.erase(pullNumber(at->first));at=manifestIn_.erase(at);}
        std::erase_if(asks_,[&](const Ask& ask){return ask.list&&ask.offerId==offerId;});
        asks_.push_back({offerId,holder,true});sendAsks();}}
      if(refused)if(auto offer=holder->lock())offer->failManifest("clipboard_transport_closed");
    });
    hooks.manifestCancel=living([this,generation](const std::string& offerId,const std::string&){
      std::lock_guard lock(pullMutex_);if(!ready_||generation!=pairGeneration_)return;
      std::erase_if(asks_,[&](const Ask& ask){return ask.list&&ask.offerId==offerId;});
      for(auto at=manifestIn_.begin();at!=manifestIn_.end();++at)if(at->second.offerId==offerId){
        const auto pull=at->first;manifestIn_.erase(at);try{emit(fields("clipboard.cancel",pull)+'}',generation);}catch(...){}pullOver(pull);break;}
    });
    if(L.onPaste){
      hooks.waiting=living([this,holder,generation](bool on){if(auto offer=holder->lock())pasteWaiting(offer->id(),on,generation);});
      hooks.operationState=living([this,holder,generation](bool on,HRESULT result){if(auto offer=holder->lock())pasteOperation(offer->id(),on,result,generation);});
    }
    return hooks;
  }
  static uint64_t pullNumber(const std::string& pull){return std::strtoull(pull.c_str()+6,nullptr,10);}
  // Asks the PC for what the offers here want, first come first served, whichever of them it is for: the relay takes a few requests at a
  // time from this side (one of a pair without the pull queue) and refuses the next one, so what is too many waits here until one is over.
  // A request gets its number and leaves under one lock, because the relay ends the connection for one that is out of order.
  // Caller holds pullMutex_.
  void sendAsks(){
    while(!asks_.empty()&&openPulls_.size()<(pullQueue_?clip::maxPrefetchDepth:size_t(1))){
      const auto ask=std::move(asks_.front());asks_.pop_front();
      const auto number=++pullCounter_;const auto pull="pullh-"+std::to_string(number);openPulls_[number]=ask.offerId;
      std::string request;
      if(ask.list){manifestIn_[pull].offer=*ask.offer;manifestIn_[pull].offerId=ask.offerId;request=fields("clipboard.manifest",pull)+",\"offerId\":"+jsonQuote(ask.offerId)+'}';}
      else{pullIdOfRange_[ask.range]=pull;rangeOfPullId_[pull]=ask.range;rangeOffers_[ask.range]=*ask.offer;
        request=fields("clipboard.pull",pull)+",\"offerId\":"+jsonQuote(ask.offerId)+",\"index\":"+std::to_string(ask.index)+",\"offset\":"+std::to_string(ask.offset)+'}';}
      try{emit(request);}catch(...){return;}  // the worker stops: every offer ends with it
    }
  }
  // A request is over (answered, failed, or its cancel has left): the next one goes. Caller holds pullMutex_.
  void pullOver(const std::string& pull){if(openPulls_.erase(pullNumber(pull)))sendAsks();}
  // The PC was heard at work on something of `from`: what the others wait for comes after it. Caller holds pullMutex_.
  void laneHeard(const std::shared_ptr<clip::PullOffer>& from){
    for(const auto& other:pullOffers_)if(other!=from)other->laneAlive();
    for(const auto& other:drops_)if(other->offer&&other->offer!=from)other->offer->laneAlive();
  }
  // Whether what offer `id` wants waits behind something else: the PC's oldest open request is another one's.
  bool behindOthers(const std::string& id){std::lock_guard lock(pullMutex_);return !openPulls_.empty()&&openPulls_.begin()->second!=id;}
  // Our client card is the only progress (no Explorer dialog) and a small set is also CF_HDROP, in an on-paste pair.
  clip::PullOptions offerOptions(const Limits& L){
    clip::PullOptions options;options.explorerProgress=!L.onPaste;options.prefetchDepth=pullQueue_?clip::maxPrefetchDepth:1;
    if(L.onPaste){if(!storage_)storage_=std::make_shared<clip::Storage>(transferParent_.empty()?clipboardTransferParent():transferParent_);options.stagingParent=storage_->parent();options.storage=storage_;}
    return options;
  }
  void publishOffer(const Limits& L,const std::string& format="tree",std::vector<clip::Item> items={}){
    const auto id=[&]{std::lock_guard lock(mutex_);return activeId_;}();
    const auto generation=pairGeneration_.load();
    auto holder=std::make_shared<std::weak_ptr<clip::PullOffer>>();auto hooks=offerHooks(holder,L);
    auto offer=format=="tree"?clip::PullOffer::create(id,std::move(pendingItems_),std::move(pendingMtimes_),std::move(hooks),{},offerOptions(L)):
               format=="deferred"?clip::PullOffer::createDeferred(id,std::move(hooks),{},offerOptions(L)):clip::PullOffer::createContent(id,format,std::move(items),std::move(hooks));
    *holder=offer;pendingItems_.clear();pendingMtimes_.clear();
    {std::lock_guard lock(pullMutex_);require(ready_&&generation==pairGeneration_);pullOffers_.push_back(offer);pasteOperations_.publish(id,generation);}
    DWORD sequence=0;
    try{sequence=access_.publishOffer(offer,receiveSequence_);}catch(...){
      offer->shutdown(ready_&&generation==pairGeneration_?"clipboard_transfer_failed":"clipboard_transport_closed");
      std::lock_guard lock(pullMutex_);pullOffers_.erase(std::remove(pullOffers_.begin(),pullOffers_.end(),offer),pullOffers_.end());pasteOperations_.retire(id,generation);syncPasteWaiting(generation);throw;}
    {std::lock_guard lock(pullMutex_);currentOffer_=offer;
      // The latest two stay answerable, and what a paste is reading besides them, up to four in all (as the relay and the PC keep them).
      while(pullOffers_.size()>clip::maxLiveOffers){
        const auto newest=pullOffers_.end()-1;
        auto old=std::find_if(pullOffers_.begin(),newest,[&](const auto& kept){return !pasteOperations_.pasting(kept->id(),pairGeneration_);});
        if(old==newest){if(pullOffers_.size()<=clip::maxPastingOffers)break;old=pullOffers_.begin();}
        pasteOperations_.retire((*old)->id(),pairGeneration_);pullOffers_.erase(old);syncPasteWaiting(pairGeneration_);}}
    ownSequence_=sequence;watch_.applied(sequence);
    emit(fields("clipboard.applied",id)+'}');noteEnd();
    // The PC withdrew this offer before it was published: it goes again at once.
    bool gone=false;{std::lock_guard lock(pullMutex_);gone=withdrawn_.erase(id)>0;}
    if(gone){offer->abortRenders("clipboard_offer_expired",true);offer->shutdown("clipboard_offer_expired");withdrawReceived(id);}
    // The relay answers with clipboard.complete, which resets this transfer; the offer outlives it.
  }  // A clipboard.chunk / item.end / error / cancel of a pull this Host requested (message thread).
  // The answer to a list request (message thread): progress, the counts, the entry pages, or the PC's error. The list goes to the
  // waiting data object once every page is there; anything malformed fails the request and cancels it at the relay.
  bool manifestIncoming(const Json& value){
    const auto type=value.get("type").string(),id=value.get("requestId").string();std::shared_ptr<clip::PullOffer> offer;
    std::vector<clip::Item> items;std::vector<int64_t> mtimes;bool complete=false,failed=false;std::string reason;
    const auto L=limits();  // mutex_ is never taken while pullMutex_ is held
    {
      std::lock_guard lock(pullMutex_);const auto found=manifestIn_.find(id);if(found==manifestIn_.end())return false;
      auto& in=found->second;offer=in.offer.lock();
      try{
        if(!offer)throw std::runtime_error("clipboard_offer_expired");
        if(type=="clipboard.manifest.progress"){
          // The PC is at work on this list: the files other pastes asked for come after it, so their waits go on.
          laneHeard(offer);offer->manifestProgress();return true;}
        if(type=="clipboard.error"||type=="clipboard.cancel"){reason=type=="clipboard.error"?value.get("reason").string():"clipboard_cancelled";manifestIn_.erase(found);}
        else if(type=="clipboard.manifest.begin"){
          require(!in.begun&&value.get("offerId").string()==in.offerId);
          in.entries=size_t(wholeNumber(value.get("entries"),L.maxEntries));in.files=size_t(wholeNumber(value.get("files"),L.maxEntries));in.tops=size_t(wholeNumber(value.get("tops"),L.maxEntries));
          in.bytes=wholeNumber(value.get("bytes"),L.maxTotalBytes);wholeNumber(value.get("skipped"),L.maxEntries);
          require(in.entries>=1&&in.tops>=1&&in.files<=in.entries);in.begun=true;offer->manifestProgress();return true;
        }else if(type=="clipboard.entries"){
          require(in.begun&&wholeNumber(value.get("start"),L.maxEntries)==in.items.size());
          const auto* values=std::get_if<Json::Array>(&value.get("entries").value);require(values&&!values->empty()&&values->size()<=256&&in.items.size()+values->size()<=in.entries);
          for(const auto& entry:*values){
            clip::Item item;item.kind=entry.get("kind").string();require(item.kind=="file"||item.kind=="dir");
            item.name=clip::treePathFromWire(wide(entry.get("path").string()),L.maxPathChars,L.maxDepth);
            if(item.name.size()>clip::maxPasteChars)throw clip::PathTooLongError(item.name.size(),clip::maxPasteChars);
            item.size=item.kind=="file"?wholeNumber(entry.get("size"),L.maxFileBytes):0;item.attributes=DWORD(wholeNumber(entry.get("attrs"),0x27))&0x27;
            in.mtimes.push_back(int64_t(wholeNumber(entry.get("mtime"),253402300799999ull)));in.items.push_back(std::move(item));
          }
          offer->manifestProgress();
          if(in.items.size()<in.entries)return true;
          size_t files=0,tops=0;uint64_t bytes=0;for(const auto& item:in.items){if(item.kind=="file"){++files;bytes+=item.size;}if(item.name.find(L'\\')==std::wstring::npos)++tops;}
          require(files==in.files&&bytes==in.bytes&&tops==in.tops);
          items=std::move(in.items);mtimes=std::move(in.mtimes);complete=true;manifestIn_.erase(found);
        }else throw std::runtime_error("Unsupported clipboard packet");
      }catch(const clip::PathTooLongError&){failed=true;reason="clipboard_path_too_long";manifestIn_.erase(id);}
      catch(const std::exception&){failed=true;reason="clipboard_transfer_failed";manifestIn_.erase(id);}
    }
    if(failed)try{emit(fields("clipboard.cancel",id)+'}');}catch(...){}
    {std::lock_guard lock(pullMutex_);pullOver(id);}
    if(!offer)return true;
    if(complete)offer->deliverManifest(std::move(items),std::move(mtimes));else offer->failManifest(reason.empty()?std::string("clipboard_transfer_failed"):reason);
    return true;
  }
  void pullIncoming(const Json& value){
    if(manifestIncoming(value))return;
    const auto type=value.get("type").string(),id=value.get("requestId").string();uint64_t range=0;std::shared_ptr<clip::PullOffer> offer;
    {std::lock_guard lock(pullMutex_);const auto found=rangeOfPullId_.find(id);if(found==rangeOfPullId_.end())return;range=found->second;const auto owner=rangeOffers_.find(range);if(owner==rangeOffers_.end())return;offer=owner->second.lock();
      if(const auto now=Clock::now();offer&&(type!="clipboard.chunk"||now-laneToldAt_>std::chrono::milliseconds(500))){laneToldAt_=now;laneHeard(offer);}}
    const auto over=[&]{std::lock_guard lock(pullMutex_);pullIdOfRange_.erase(range);rangeOfPullId_.erase(id);rangeOffers_.erase(range);pullOver(id);};
    if(!offer){if(type!="clipboard.chunk")over();return;}
    if(type=="clipboard.chunk"){
      const auto bytes=clipboardChunk(value.get("data").string(),clip::formatsChunkBytes);
      offer->deliver(range,wholeNumber(value.get("offset"),clip::scaleBytes),bytes);
    }else if(type=="clipboard.item.end"){
      offer->finish(range,value.get("sha256").string());over();
    }else if(type=="clipboard.error"||type=="clipboard.cancel"){
      // The user cancelled the paste on the PC (its card): the application waiting here must not carry on with the next file or the next format.
      const bool userCancelled=type=="clipboard.error"&&value.get("reason").string()=="clipboard_cancelled";
      offer->fail(range,type=="clipboard.cancel"?std::string("clipboard_cancelled"):value.get("reason").string());
      if(userCancelled){{std::lock_guard lock(pullMutex_);pasteOperations_.cancel(offer->id(),pairGeneration_);syncPasteWaiting(pairGeneration_);}offer->abortRenders("clipboard_cancelled",true);}
      over();
    }
  }
  // The session ended or the channel closed: pulls fail, the published virtual files leave the clipboard, kept offers go.
  void closeOffers(bool withdraw){
    std::vector<std::shared_ptr<clip::PullOffer>> old;std::shared_ptr<clip::PullOffer> current;offers_.clear();
    {std::lock_guard lock(pullMutex_);old.swap(pullOffers_);for(auto& drop:drops_){drop->off=true;if(drop->offer)old.push_back(drop->offer);drop->lane->end();}drops_.clear();asks_.clear();openPulls_.clear();current=std::move(currentOffer_);rangeOffers_.clear();pullIdOfRange_.clear();rangeOfPullId_.clear();withdrawn_.clear();manifestIn_.clear();pasteOperations_.clear();waitingNow_=false;waitingSent_=false;}
    if(withdraw&&current)try{if(const DWORD sequence=access_.withdrawOffer(current)){ownSequence_=sequence;watch_.applied(sequence);}}catch(...) {}
    ownSequence_=0;for(auto& offer:old)offer->shutdown("clipboard_transport_closed");
  }
  // Renders (blocking GetData) of every offer this Host published end: a newer copy replaces what they would hand over.
  // (A paste that already asked for a deferred offer's list keeps waiting for it: it has begun, as a paste reading files has.)
  void supersedeRenders(){std::vector<std::shared_ptr<clip::PullOffer>> live;{std::lock_guard lock(pullMutex_);live=pullOffers_;}for(auto& offer:live)offer->supersedeRenders("clipboard_offer_expired");}
  // Every offer an application here may be reading: the copies, and the dropped files (those end with `endDrops`).
  std::vector<std::shared_ptr<clip::PullOffer>> liveOffers(bool endDrops){
    std::lock_guard lock(pullMutex_);auto live=pullOffers_;
    for(auto& drop:drops_){if(endDrops)drop->off=true;if(drop->offer)live.push_back(drop->offer);}
    return live;
  }
  // ---- Dragged files (file-drag-v1) --------------------------------------------------------------------
  // The service's helper has looked into the drag of this desktop (drag_files.hpp): the paths come in pages, then the PC is told how
  // many there are. Their list and their bytes are asked for as a paste asks for a deferred copy's. Message thread.
  void takeGrab(const Json& value,uint64_t generation){
    const auto id=value.get("requestId").string(),result=value.get("result").string();const auto* paths=std::get_if<Json::Array>(&value.get("paths").value);
    if(!drag_||!clip::grabRequestId(id)||!paths||(result!="files"&&result!="none"&&result!="failed"))return;
    if(grab_.id!=id)grab_=Grab{id,{}};
    const auto answer=[&](const char* word,const std::string& more){grab_=Grab{};try{emit(fields("clipboard.grab.result",id)+",\"result\":"+jsonQuote(word)+more+'}',generation?generation:pairGeneration_.load());}catch(...){}};
    const auto milliseconds=uint64_t(std::clamp(value.get("ms").number(0),0.0,600000.0));
    const auto failed=[&](const char* reason){diagnosticGrab(ClipboardDiagnostic::dragFailed,reason,0,milliseconds);answer("failed",",\"reason\":"+jsonQuote(reason));};
    if(result=="none")return answer("none",{});
    if(result=="failed")return failed(check_()?"clipboard_transfer_failed":"no_interactive_session");
    const auto L=limits();
    for(const auto& path:*paths){grab_.paths.emplace_back(wide(path.string()));if(grab_.paths.size()>L.maxFiles)return failed("clipboard_limits_exceeded");}
    if(value.get("more").boolean())return;
    if(!filesToLocal_)return failed("clipboard_policy_denied");
    if(grab_.paths.empty())return failed("clipboard_transfer_failed");
    const auto count=grab_.paths.size();offers_.addDropped(id,std::move(grab_.paths));
    diagnosticGrab(ClipboardDiagnostic::dragFound,nullptr,count,milliseconds);answer("files",",\"count\":"+std::to_string(count));
  }
  void diagnosticGrab(uint32_t stage,const char* reason,size_t items,uint64_t milliseconds){
    if(stopped_)return;
    try{send_("{\"type\":\"clip.diag\",\"sessionId\":"+jsonQuote(sessionId_)+",\"stage\":"+std::to_string(stage)+",\"ok\":"+(reason?"false":"true")+",\"error\":"+std::to_string(reason?clipboardReasonCode(reason):0)+",\"cause\":0,\"format\":6,\"items\":"+std::to_string(std::min<size_t>(items,65535))+",\"kib\":"+std::to_string(milliseconds)+'}');}catch(...){}
  }
  // ---- Dropped files (file-drop-v1) --------------------------------------------------------------------
  // The PC's user let go of files over the picture. They cross like a deferred copy: the list and the bytes are asked for by whoever
  // takes them here. The copy on the clipboard has nothing to do with it and stays. Message thread; the work is the drop thread's.
  void takeDrop(const Json& value,uint64_t generation){
    const auto id=value.get("requestId").string(),track=value.get("track").string();const double x=value.get("x").number(-1),y=value.get("y").number(-1);
    if(!drop_||!clip::dropRequestId(id)||!(x>=0&&x<=1)||!(y>=0&&y<=1)||track.size()>3||track.find_first_not_of("0123456789")!=std::string::npos)return;
    // One program is still inside its drop: whatever it does then would be done to this one too.
    if(dropping_){endDrop(id,"failed","clipboard_busy",generation);diagnosticDrop(ClipboardDiagnostic::dropFailed,"clipboard_busy",{},0);return;}
    auto drop=std::make_shared<ClipboardDrop>();drop->id=id;std::shared_ptr<clip::PullOffer> oldest;std::vector<std::shared_ptr<ClipboardDropLane>> ended;bool full=false;
    {std::lock_guard lock(pullMutex_);if(dropsOver_)return;
      for(auto at=dropLanes_.begin();at!=dropLanes_.end();)if((*at)->over()){ended.push_back(*at);at=dropLanes_.erase(at);}else ++at;
      if(drops_.size()>=clip::maxLiveDrops){
        // The one nobody has read for the longest goes; a copy under way is never cut for a new one.
        auto victim=drops_.end();
        for(auto at=drops_.begin();at!=drops_.end();++at)if((*at)->offer&&!(*at)->offer->reading()&&(victim==drops_.end()||(*at)->offer->lastRead()<(*victim)->offer->lastRead()))victim=at;
        if(victim==drops_.end())full=true;
        else{(*victim)->off=true;oldest=(*victim)->offer;(*victim)->lane->end();pasteOperations_.retire((*victim)->id,pairGeneration_);drops_.erase(victim);syncPasteWaiting(pairGeneration_);}}
      if(!full){drops_.push_back(drop);dropLanes_.push_back(drop->lane);}}
    if(full){endDrop(id,"failed","clipboard_busy",generation);diagnosticDrop(ClipboardDiagnostic::dropFailed,"clipboard_busy",{},0);return;}
    if(oldest)oldest->shutdown("clipboard_offer_expired");
    if(!drop->lane->post([this,drop,x,y,track,generation]{runDrop(drop,x,y,track,generation);}))retireDrop(id);
  }
  // The session ends: the threads of the drops end with it. One that is inside a program that does not come back is left behind, and
  // finds `dropLife_` over when it does.
  void stopDrops(){
    std::vector<std::shared_ptr<ClipboardDropLane>> lanes;{std::lock_guard lock(pullMutex_);dropsOver_=true;lanes.swap(dropLanes_);}
    for(const auto& lane:lanes)lane->end();
    bool left=false;const auto until=Clock::now()+std::chrono::seconds(2);
    for(const auto& lane:lanes)if(!lane->stop(std::chrono::duration_cast<std::chrono::milliseconds>(until-Clock::now())))left=true;
    if(left){std::lock_guard lock(dropLife_->mutex);dropLife_->alive=false;}
  }
  // Nobody wants the drop any more (the PC took it back, it was refused, it failed): what reads it ends.
  void retireDrop(const std::string& id){
    std::shared_ptr<clip::PullOffer> offer;
    {std::lock_guard lock(pullMutex_);const auto found=std::find_if(drops_.begin(),drops_.end(),[&](const auto& kept){return kept->id==id;});if(found==drops_.end())return;
      (*found)->off=true;offer=(*found)->offer;(*found)->lane->end();drops_.erase(found);pasteOperations_.retire(id,pairGeneration_);syncPasteWaiting(pairGeneration_);}
    if(offer){offer->abortRenders("clipboard_offer_expired",true);offer->shutdown("clipboard_offer_expired");}
  }
  void endDrop(const std::string& id,const char* result,const char* reason,uint64_t generation){
    try{emit(fields("clipboard.drop.result",id)+",\"result\":"+jsonQuote(result)+(reason?",\"reason\":"+jsonQuote(reason):std::string())+'}',generation?generation:pairGeneration_.load());}catch(...){}
  }
  // The reason a drop failed with, as the relay knows it: the PC's own word for its list or file, or this side's.
  static const char* dropReason(const std::string& what){
    for(const char* known:{"clipboard_cancelled","clipboard_file_unavailable","clipboard_selected_file_changed","clipboard_limits_exceeded","no_interactive_session","unsupported_clipboard_format"})if(what==known)return known;
    return manifestReason(what);
  }
  // hostAction 253, one record per drop: what became of it, what was under it (items: 1 Explorer, 2 another program) and how long it took
  // from the request to the answer (kib: milliseconds).
  void diagnosticDrop(uint32_t stage,const char* reason,const ClipboardDropTarget& target,uint64_t milliseconds){
    if(stopped_)return;
    try{send_("{\"type\":\"clip.diag\",\"sessionId\":"+jsonQuote(sessionId_)+",\"stage\":"+std::to_string(stage)+",\"ok\":"+(stage==ClipboardDiagnostic::dropTaken?"true":"false")+",\"error\":"+std::to_string(reason?clipboardReasonCode(reason):0)+",\"cause\":0,\"format\":6,\"items\":"+std::to_string(!target.window?0:target.explorer?1:2)+",\"kib\":"+std::to_string(std::min<uint64_t>(milliseconds,4294967295ull))+'}');}catch(...){}
  }
  // The drop's own thread. Everything before dropAt ends promptly when the session does (the offer is shut down); dropAt may not come back
  // for as long as the program under the point keeps it, so nothing of this worker is touched after it without `dropLife_`.
  void runDrop(const std::shared_ptr<ClipboardDrop>& drop,double x,double y,const std::string& track,uint64_t generation){
    const auto began=Clock::now();const auto took=[began]{return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-began).count());};
    ClipboardDropTarget target;bool mine=false,put=false;
    const auto failed=[&](const std::string& what){
      if(drop->off){retireDrop(drop->id);return;}
      const char* reason=dropReason(what);endDrop(drop->id,"failed",reason,generation);diagnosticDrop(ClipboardDiagnostic::dropFailed,reason,target,took());retireDrop(drop->id);};
    try{
      // The connection's first message may still be with the worker's own thread, and nothing can be said before it: a drop that waited
      // too long for it is answered then, not left without a word (the PC gives up after 30 s).
      while(!ready_&&!drop->off&&!stopped_&&took()<20000)Sleep(5);
      if(drop->off||stopped_||!ready_||(generation&&generation!=pairGeneration_)){retireDrop(drop->id);return;}
      if(took()>uint64_t(access_.dropReadyWait.count()))return failed("clipboard_busy");
      const auto L=limits();
      if(!filesToRemote_)return failed("clipboard_policy_denied");
      if(!check_())return failed("clipboard_desktop_unavailable");
      const auto at=access_.dropPoint?access_.dropPoint(x,y,track):std::nullopt;
      if(!at)return failed("clipboard_transfer_failed");
      target=access_.dropTarget(*at);
      clip::PullOptions options;options.explorerProgress=!L.onPaste;options.prefetchDepth=pullQueue_?clip::maxPrefetchDepth:1;
      options.storage=std::make_shared<clip::Storage>(transferParent_.empty()?clipboardTransferParent():transferParent_);options.stagingParent=options.storage->parent();
      auto holder=std::make_shared<std::weak_ptr<clip::PullOffer>>();
      auto offer=clip::PullOffer::createDeferred(drop->id,offerHooks(holder,L,dropLife_),{},options);*holder=offer;
      const auto keep=[&](const std::shared_ptr<clip::PullOffer>& next){std::lock_guard lock(pullMutex_);if(drop->off)return false;drop->offer=next;return true;};
      if(!keep(offer))return;
      {std::lock_guard lock(pullMutex_);pasteOperations_.publish(drop->id,pairGeneration_);}
      // The list comes first: a set that cannot be sent is said now, before anything is put down, and no program waits for it inside its
      // drop. One that is still being walked after that is put down without it; one the PC has not begun, because it is sending something
      // else, is not (the user has moved on by the time it would land).
      const auto unlisted=offer->awaitList(access_.dropListWait);
      if(!unlisted.empty()&&unlisted!="clipboard_timeout")return failed(unlisted);
      if(!unlisted.empty()&&behindOthers(drop->id))return failed("clipboard_busy");
      // A program other than Explorer may take only real files, and many look into the list before they say yes: a small set is brought
      // over first.
      bool real=target.explorer;
      if(!target.explorer){
        if(unlisted.empty()){
          std::vector<clip::Item> entries;std::vector<int64_t> mtimes;(void)offer->listed(entries,mtimes);
          auto realHolder=std::make_shared<std::weak_ptr<clip::PullOffer>>();
          auto files=clip::PullOffer::create(drop->id,std::move(entries),std::move(mtimes),offerHooks(realHolder,L,dropLife_),{},options);*realHolder=files;
          if(files->realFiles()){
            if(!keep(files))return;
            const auto unread=files->prepareRealFiles(access_.dropFilesWait);if(!unread.empty())return failed(unread=="clipboard_timeout"&&behindOthers(drop->id)?std::string("clipboard_busy"):unread);
            offer=files;real=true;
          }
        }
      }
      // One pointer, one drop at a time: another one that is being put down now goes first.
      const auto turn=Clock::now();
      for(bool free=false;!dropping_.compare_exchange_strong(free,true);free=false){
        if(drop->off||stopped_){retireDrop(drop->id);return;}
        if(Clock::now()-turn>std::chrono::seconds(3))return failed("clipboard_busy");
        Sleep(10);
      }
      mine=true;
      if(drop->off||stopped_){dropping_=false;retireDrop(drop->id);return;}
      if(!check_()){dropping_=false;return failed("clipboard_desktop_unavailable");}
      // The window that was under the place when the files were let go of must still be there: never into another one.
      clip::DropResult result=clip::DropResult::refused;
      const auto life=dropLife_;
      if(access_.dropTarget(*at).window==target.window){
        clip::DropHooks hooks;hooks.cancelled=[drop]{return drop->off.load();};hooks.pointer=access_.holdPointer;
        IDataObject* object=offer->dataObject();struct Release{IDataObject* object;~Release(){object->Release();}} release{object};
        const auto drops=access_.dropAt;put=true;
        try{result=drops(object,*at,hooks);}catch(...){result=clip::DropResult::failed;}
        // Explorer begins its copy before it answers. One that says yes and asks for nothing saves nothing (a rule of this Windows): the
        // PC must not read "sent". Another program may well read later.
        if(result==clip::DropResult::taken&&target.explorer&&!offer->used()){
          clip::drop_detail::pump(int(access_.dropUseWait.count()),[&]{return offer->used()||drop->off;});
          if(!offer->used())result=clip::DropResult::failed;
        }
      }
      std::lock_guard lock(life->mutex);if(!life->alive)return;dropping_=mine=false;
      switch(result){
        case clip::DropResult::taken:endDrop(drop->id,"taken",nullptr,generation);diagnosticDrop(ClipboardDiagnostic::dropTaken,nullptr,target,took());return;
        // A program that takes only real files, and a set too large for them: that is another answer than a place that takes none.
        case clip::DropResult::refused:if(put&&!real&&!drop->off)return failed("unsupported_clipboard_format");
          if(!drop->off)endDrop(drop->id,"refused",nullptr,generation);diagnosticDrop(ClipboardDiagnostic::dropRefused,nullptr,target,took());retireDrop(drop->id);return;
        case clip::DropResult::busy:return failed("clipboard_busy");
        case clip::DropResult::cancelled:return failed("clipboard_cancelled");
        default:return failed("clipboard_transfer_failed");
      }
    }catch(const std::exception& error){if(mine)dropping_=false;failed(error.what());}
  }
  // The PC withdrew an offer (its clipboard changed). Message thread: what waits for it ends at once.
  void retireOffer(const std::string& id){
    std::shared_ptr<clip::PullOffer> found;
    {std::lock_guard lock(pullMutex_);for(auto& offer:pullOffers_)if(offer->id()==id)found=offer;pasteOperations_.retire(id,pairGeneration_);syncPasteWaiting(pairGeneration_);withdrawn_.insert(id);while(withdrawn_.size()>16)withdrawn_.erase(withdrawn_.begin());}
    if(found){found->abortRenders("clipboard_offer_expired",true);found->shutdown("clipboard_offer_expired");}
  }
  // Worker thread: the withdrawn offer leaves the clipboard if (and only if) it is still what the clipboard holds.
  void withdrawReceived(const std::string& id){
    std::shared_ptr<clip::PullOffer> found;
    {std::lock_guard lock(pullMutex_);for(auto at=pullOffers_.begin();at!=pullOffers_.end();++at)if((*at)->id()==id){found=*at;pullOffers_.erase(at);break;}if(found&&currentOffer_==found)currentOffer_.reset();pasteOperations_.retire(id,pairGeneration_);syncPasteWaiting(pairGeneration_);}
    if(!found)return;
    try{if(const DWORD sequence=access_.withdrawOffer(found)){ownSequence_=sequence;watch_.applied(sequence);}}catch(...) {}
  }
  // This Host's own clipboard changed: the offers it kept are no longer served; the PC clears what it published for them.
  // One a paste on the PC is still reading stays until that paste has been quiet (OfferRegistry::pasteHold), as RDP keeps
  // locked clipboard data: copying something else in the VM does not break a paste already under way.
  void withdrawKeptOffers(){
    for(const auto& id:offers_.dropIdle())try{emit(fields("clipboard.offer.withdraw",id)+'}');}catch(...) {}
  }
  // A paste in the VM is waiting for the PC's data (any thread). The first wait is reported at once; the end only after 1.5 s without one,
  // so that a paste of many small files is one waiting episode.
  void syncPasteWaiting(uint64_t generation){  // caller holds pullMutex_
    if(stopped_||!ready_||generation!=pairGeneration_)return;const bool on=pasteOperations_.waiting();
    if(on){waitingNow_=true;if(!waitingSent_.exchange(true)){const auto number=++waitingCounter_;try{emit("{\"type\":\"clipboard.paste.waiting\",\"requestId\":\"wait-"+std::to_string(number)+"\",\"active\":true}",generation);}catch(...) {}}return;}
    waitingNow_=false;if(owner_)PostMessageW(owner_,WM_APP+41,0,0);
  }
  void pasteWaiting(const std::string& id,bool on,uint64_t generation){
    std::lock_guard lock(pullMutex_);if(stopped_||!ready_||generation!=pairGeneration_)return;
    pasteOperations_.reading(id,generation,on);syncPasteWaiting(generation);
  }
  void pasteOperation(const std::string& id,bool on,HRESULT result,uint64_t generation){
    bool ended=false;
    {std::lock_guard lock(pullMutex_);if(stopped_||!ready_||generation!=pairGeneration_)return;ended=pasteOperations_.operation(id,generation,on);syncPasteWaiting(generation);}
    if(ended&&!on)if(const auto reason=clip::pullOperationFailure(result))diagnostic(ClipboardDiagnostic::pullFailed,false,clipboardReasonCode(reason),0,true);
  }
  void endWaiting(){
    if(owner_)KillTimer(owner_,4);
    if(!waitingNow_&&waitingSent_.exchange(false)){try{emit("{\"type\":\"clipboard.paste.waiting\",\"requestId\":\"wait-"+std::to_string(waitingCounter_.load())+"\",\"active\":false}");}catch(...) {}}
  }
  void receiveBegin(const Json& value){
    const auto id=value.get("requestId").string();if(!beginId(id,false))return;const auto L=limits();current();receiveSequence_=access_.watch.sequence();const auto format=value.get("format").string();ackPolicy_=clip::AckPolicy(L.formats);
    if(format=="richtext"||format=="image"||format=="tree"){require(L.formats);textFormat_=format=="richtext";permitted(false,textFormat_);echo_=false;beginFormats(value,format,L);return;}
    textFormat_=format=="text";require(textFormat_||format=="files");permitted(false,textFormat_);
    std::vector<std::wstring> names;
    if(textFormat_){const double size=value.get("size").number(-1);require(size>=0&&std::floor(size)==size);if(size>double(L.maxTextBytes))throw std::runtime_error("clipboard_text_too_large");sizes_.push_back(uint64_t(size));text_.reserve(size_t(size));noteBegin(false,1,1,uint64_t(size));}
    else{const auto* values=std::get_if<Json::Array>(&value.get("files").value);require(values&&!values->empty());if(values->size()>L.maxFiles)throw std::runtime_error("clipboard_file_count_limit");std::vector<clip::FileDescription> descriptions;uint64_t total=0;for(const auto& item:*values){const double size=item.get("size").number(-1);require(size>=0&&std::floor(size)==size);if(size>double(L.maxFileBytes))throw std::runtime_error("clipboard_file_name_or_size_limit");if(uint64_t(size)>L.maxTotalBytes-total)throw std::runtime_error("clipboard_total_size_limit");total+=uint64_t(size);descriptions.push_back({wide(item.get("name").string()),uint64_t(size)});names.push_back(descriptions.back().name);sizes_.push_back(uint64_t(size));}noteBegin(false,2,descriptions.size(),total);if(!storage_)storage_=std::make_shared<clip::Storage>(transferParent_.empty()?clipboardTransferParent():transferParent_);storage_->prepare(total,currentFiles());receiver_=std::make_unique<clip::FileReceiver>(storage_->parent(),descriptions);receiveExpected_=descriptions;}
    // Candidate echo: same format, names and sizes as our last read; every
    // item digest must also match before the commit may keep the clipboard.
    echo_=lastSent_&&lastSent_->text==textFormat_&&lastSent_->sizes==sizes_&&(textFormat_||lastSent_->names==names);
  }
  void receive(const Json& value){
    const auto type=value.get("type").string(),id=value.get("requestId").string();
    const auto generation=clipboardGenerationNumber(value.get("_channelGeneration").number());
    if(generation&&(generation<pairGeneration_||(type!="clipboard.ready"&&type!="clipboard.channel.closed"&&generation!=pairGeneration_)))return;
    if(type=="clipboard.channel.closed"||(type=="clipboard.error"&&id.empty())){ready_=false;cancelReceive();reset();closeOffers(true);std::lock_guard lock(mutex_);sequenceConfigured_=false;sequenceSync_=false;requestSequence_=clip::RequestSequence{};used_.clear();lastSent_.reset();return;}
    if(type=="clipboard.ready"){require(value.get("protocol").string()=="clipboard-v1"&&value.get("sessionId").string()==sessionId_);std::lock_guard lock(mutex_);const bool sync=value.get("clipboardSync").boolean();require(!sequenceConfigured_||sync==sequenceSync_);sequenceSync_=sync;sequenceConfigured_=true;pairGeneration_=clipboardGenerationNumber(value.get("_channelGeneration").number());settled_=sync&&limits_.onPaste&&value.get("clipboardSettled").string()=="text-image-250-v1";intent_=settled_&&value.get("clipboardIntent").string()=="text-image-pending-v1";watchEpoch_=0;intentSequence_.reset();intentKind_.clear();ready_=true;return;}
    if(type=="clipboard.watch"){
      DWORD before=0;
      {
        std::lock_guard lock(mutex_);
        if(value.get("_watchSerial").number(-1)!=double(watchSerial_))return;
        if(intent_){const auto epoch=uint32_t(wholeNumber(value.get("watchEpoch"),0xffffffff));require(epoch>0);
          if(value.get("enabled").boolean()){if(epoch<=watchEpoch_)return;watchEpoch_=epoch;intentSequence_.reset();intentKind_.clear();}
          else if(epoch!=watchEpoch_)return;}
        watchWanted_=ready_&&value.get("enabled").boolean();
        before=watchStartSequence_;
      }
      syncWatch(before);return;}
    if(type=="clipboard.offer.withdraw"){withdrawReceived(id);return;}
    require(ready_);
    if(type=="clipboard.read"){read(value);return;}
    if(type=="clipboard.pull"){queueServe(value);return;}
    if(type=="clipboard.manifest"){serveManifest(value);return;}
    if(type=="clipboard.offer"){receiveOffer(value);return;}
    if(type=="clipboard.begin"){receiveBegin(value);return;}
    {std::lock_guard lock(mutex_);if(id!=activeId_||activeId_.empty()){
      // A pull that has already ended (the PC's cancel queued behind the read it stopped, a late ack): message() drops these while
      // they arrive; one queued while its pull was still running is dropped here, not reported as a second failure of that pull.
      if(clip::pullRequestId(id))return;
      if(sequenceSync_)require(requestSequence_.inspect(id)==clip::RequestSequenceStatus::Retired);return;}}
    if(type=="clipboard.cancel"||type=="clipboard.error"){
      // The peer ended the active transfer: who reported it and the reason it gave.
      if(diagActive_){diagnostic(type=="clipboard.cancel"?ClipboardDiagnostic::peerCancelled:ClipboardDiagnostic::peerFailed,false,type=="clipboard.error"?clipboardReasonCode(value.get("reason").string()):0);diagActive_=false;}
      cancelReceive();reset();return;}
    if(type=="clipboard.complete"){reset();return;}
    current();permitted(false,textFormat_);
    if(type=="clipboard.entries")receiveEntries(value);
    else if(type=="clipboard.chunk"){
      require(index_<sizes_.size()&&value.get("index").number(-1)==double(index_)&&value.get("offset").number(-1)==double(offset_));const auto bytes=clipboardChunk(value.get("data").string(),limits().chunkBytes());require(bytes.size()<=sizes_[index_]-offset_);if(incoming_)incoming_->append(index_,offset_,bytes);else if(textFormat_)text_.insert(text_.end(),bytes.begin(),bytes.end());else receiver_->append(index_,offset_,bytes);offset_+=bytes.size();
      // A windowed pair is acknowledged cumulatively (every few chunks); stop and wait acknowledges each chunk.
      if(ackPolicy_.chunk(bytes.size()))emit(fields("clipboard.chunk.ack",id)+",\"index\":"+std::to_string(index_)+",\"offset\":"+std::to_string(offset_)+'}');
    }else if(type=="clipboard.item.end"){
      require(index_<sizes_.size()&&value.get("index").number(-1)==double(index_)&&offset_==sizes_[index_]);if(incoming_){incoming_->finish(index_,value.get("sha256").string());}else if(textFormat_){require(clipboardDigest(text_)==value.get("sha256").string());const auto decoded=wide(std::string(text_.begin(),text_.end()));require(decoded.size()<=limits().maxTextUnits&&decoded.find(L'\0')==std::wstring::npos);}else{receiver_->finish(index_,value.get("sha256").string());receiveDigests_.push_back(value.get("sha256").string());}
      if(echo_&&(index_>=lastSent_->digests.size()||lastSent_->digests[index_]!=value.get("sha256").string()))echo_=false;
      ackPolicy_.itemEnd();emit(fields("clipboard.item.ack",id)+",\"index\":"+std::to_string(index_)+'}');index_++;offset_=0;
    }else if(type=="clipboard.commit"){
      require(index_==sizes_.size()&&(!sizes_.empty()||incoming_));current();permitted(false,textFormat_);
      if(incoming_){require(incoming_->complete());const DWORD sequence=incoming_->commit(owner_,receiveSequence_,&access_.publishers);published_=true;
        // A tree served as virtual files (absolute paths of MAX_PATH or more) is a data object no window of ours owns: its sequence marks it as our own, like an offer.
        if(incoming_->publishedVirtual())ownSequence_=sequence;
        watch_.applied(sequence);emit(fields("clipboard.applied",id)+'}');noteEnd();reset();return;}
      // An older client that did not recognise our content sends
      // it straight back. Byte-identical to the last read, and the clipboard
      // has not changed since: it already holds this content. Keep it (and
      // its original paths) and discard the private copy.
      if(echo_&&access_.watch.sequence()==lastSent_->sequence&&holdsReceived()&&access_.watch.sequence()==lastSent_->sequence){if(receiver_)receiver_->cancel();emit(fields("clipboard.applied",id)+'}');noteEnd();reset();return;}
      DWORD sequence=0;if(textFormat_)sequence=access_.putText(owner_,wide(std::string(text_.begin(),text_.end())),receiveSequence_);else{auto paths=receiver_->commit();receiver_.reset();try{storage_->record(paths,sizes_);sequence=access_.putFiles(owner_,paths,receiveSequence_);published_=true;}catch(...){if(clip::expireFiles(storage_->parent(),paths))storage_->forget(paths);throw;}}watch_.applied(sequence);emit(fields("clipboard.applied",id)+'}');noteEnd();reset();
    }else throw std::runtime_error("Unsupported clipboard packet");
  }
  // A copy can change the clipboard several times in a row (the application
  // publishing in steps, delayed rendering, other listeners adding formats).
  // Announce it once, with the latest sequence, after this much quiet, so the
  // client reads the settled content instead of an intermediate state.
  static constexpr UINT changeQuietMillis=250;
  // A copy of files (CF_HDROP, a shell item list or virtual files on the clipboard) is announced after less quiet. Its read is safe
  // against a copy that is still changing: an intent pair reads it bound to the announced sequence (read() refuses it as
  // clipboard_changed before and after reading if the clipboard moved on), every clipboard state is complete (one EmptyClipboard ...
  // CloseClipboard or OleSetClipboard), and a later step is a new change: announced again, the offer of the earlier step withdrawn.
  // Text and images keep 250 ms: the settled hint (text-image-250-v1) promises it and lets the client read them unbound at once.
  static constexpr UINT fileQuietMillis=80;
  static UINT quietFor(uint32_t formats){return (formats&7u)?fileQuietMillis:changeQuietMillis;}
  std::optional<DWORD> pendingChange_;
  DWORD awaySequence_=0;  // syncWatch: the last sequence the watch saw before the desktop went away
  uint64_t pendingChangeAt_=0;
  std::string copyKind(uint32_t formats){
    if(formats&7u)return "other";
    if(textToLocal_&&(formats&8u))return (formats&32u)?"richtext":"text";
    if(filesToLocal_&&(formats&16u))return "image";
    return "other";
  }
  void emitIntent(DWORD sequence,const std::string& kind){
    if(!intent_||!watchEpoch_||!ready_||!watchWanted_||stopped_)return;
    if(intentSequence_&&*intentSequence_==sequence&&intentKind_==kind)return;
    intentSequence_=sequence;intentKind_=kind;
    emit("{\"type\":\"clipboard.intent\",\"sessionId\":"+jsonQuote(sessionId_)+",\"sequence\":"+std::to_string(sequence)+",\"kind\":"+jsonQuote(kind)+",\"watchEpoch\":"+std::to_string(watchEpoch_)+'}');
  }
  void observedChange(DWORD sequence){
    pendingChange_=sequence;pendingChangeAt_=access_.monotonic();
    const auto before=access_.watch.sequence();const auto formats=access_.formats();const auto after=access_.watch.sequence();
    if(intent_)emitIntent(sequence,before==sequence&&after==sequence?copyKind(formats):"other");
    if(owner_)SetTimer(owner_,2,quietFor(formats),nullptr);
  }
  void flushChange(){
    if(owner_)KillTimer(owner_,2);
    if(pendingChange_){
      // Text and images: the full 250 ms (settledQuietRemaining). Files: fileQuietMillis, judged on what the clipboard holds now.
      const auto now=access_.monotonic();const auto elapsed=now>=pendingChangeAt_?now-pendingChangeAt_:0;
      const auto remaining=(access_.formats()&7u)?(elapsed>=fileQuietMillis?0u:UINT(fileQuietMillis-elapsed)):clip::settledQuietRemaining(pendingChangeAt_,now);
      if(remaining){if(owner_)SetTimer(owner_,2,remaining,nullptr);return;}}
    const auto sequence=pendingChange_;pendingChange_.reset();
    if(sequence&&!stopped_){
      if(watch_.active()){
        if(access_.watch.sequence()!=*sequence){watch_.changed();return;}
        const auto formats=access_.formats();
        if(access_.watch.sequence()!=*sequence){watch_.changed();return;}
        const bool hint=clip::settledTextImageHint(settled_,textToLocal_,filesToLocal_,formats);
        emitIntent(*sequence,copyKind(formats));
        if(limits().onPaste)withdrawKeptOffers();
        emit("{\"type\":\"clipboard.changed\",\"sessionId\":"+jsonQuote(sessionId_)+",\"sequence\":"+std::to_string(*sequence)+(hint?",\"settled\":\"text-image-250-v1\"":"")+(intent_?",\"watchEpoch\":"+std::to_string(watchEpoch_):"")+'}');note(ClipboardDiagnostic::changeAnnounced,0,formats);}
      else note(ClipboardDiagnostic::changeDropped,ClipboardNote::notActive);
    }
  }
  // The listener's own check (validate, a change, registration): whichever call first finds the desktop away while the listener is
  // open keeps the sequence it saw last as the baseline (an older one that still waits is kept), so a copy made meanwhile is announced
  // when the listener comes back. Only syncWatch's own check kept it: a desktop that went away just after that check lost it.
  bool watchCheck(){
    if(stopped_||!ready_||!watchWanted_||!(textToLocal_||filesToLocal_))return false;
    if(check_())return true;
    if(watch_.active()&&!awaySequence_)awaySequence_=watch_.lastSequence();
    return false;
  }
  void syncWatch(DWORD before=0) {
    try {
      const bool wanted=!stopped_&&ready_&&watchWanted_&&(textToLocal_||filesToLocal_),allowed=wanted&&check_();
      if(!allowed){
        // An announcement that was waiting for the copy to settle is lost with the listener: say why.
        if(pendingChange_&&!stopped_)note(ClipboardDiagnostic::changeDropped,(ready_&&!watchWanted_)?ClipboardNote::watchDisabled:ClipboardNote::notAllowed);
        // Only the desktop away (a UAC prompt, Ctrl+Alt+Del, the lock screen) while the watch is wanted: timer 1
        // keeps asking every 500 ms, so the listener comes back with the desktop, and a copy made before it does
        // is announced then (the sequence at closing is its baseline). It used to stay closed until the client
        // asked again, and a copy in the desktop after a UAC prompt never reached the PC.
        if(!wanted)awaySequence_=0;else if(watch_.active())awaySequence_=watch_.lastSequence();
        watch_.close();pendingChange_.reset();if(owner_){KillTimer(owner_,2);if(wanted)SetTimer(owner_,1,500,nullptr);else KillTimer(owner_,1);}return;}
      if(!watch_.active()) {
        const bool listening=watch_.enable(owner_,sessionId_).has_value();
        if(!listening||!SetTimer(owner_,1,100,nullptr)){note(ClipboardDiagnostic::watchFailed,listening?ClipboardNote::timerFailed:ClipboardNote::listenerRejected);watch_.close();watchWanted_=false;awaySequence_=0;return;}
        // The baseline stays until the listener has checked it: a desktop that goes away again while it registers keeps it.
        awaySequence_=before?before:awaySequence_;watch_.changedDuringRegistration(awaySequence_);if(watch_.active())awaySequence_=0;
      }
      watch_.validate();
    } catch (...) {note(ClipboardDiagnostic::watchFailed,ClipboardNote::watchException);watch_.close();watchWanted_=false;if(owner_)KillTimer(owner_,1);}
  }
  static LRESULT CALLBACK windowProcedure(HWND window,UINT message,WPARAM wparam,LPARAM lparam) {
    if(message==WM_NCCREATE)SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams));
    auto* self=reinterpret_cast<ClipboardWorker*>(GetWindowLongPtrW(window,GWLP_USERDATA));
    if(self&&(message==WM_CLIPBOARDUPDATE||(message==WM_TIMER&&wparam==1))) {
      try {self->syncWatch();if(message==WM_CLIPBOARDUPDATE)self->watch_.changed();}
      catch (...) {self->watch_.close();self->watchWanted_=false;}
      return 0;
    }
    if(self&&message==WM_APP+41){SetTimer(window,4,1500,nullptr);return 0;}
    if(self&&message==WM_TIMER&&wparam==4){self->endWaiting();return 0;}
    if(self&&message==WM_TIMER&&wparam==2) {
      try {self->syncWatch();self->flushChange();} catch (...) {self->pendingChange_.reset();}
      return 0;
    }
    if(message==WM_NCDESTROY)SetWindowLongPtrW(window,GWLP_USERDATA,0);
    return DefWindowProcW(window,message,wparam,lparam);
  }
  void pump(DWORD timeout) {
    const HANDLE event=wake_.value;
    MsgWaitForMultipleObjectsEx(1,&event,timeout,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
    syncWatch();
    MSG message{};while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)) {
      if(message.message==WM_QUIT){stopped_=true;break;}
      TranslateMessage(&message);DispatchMessageW(&message);
    }
  }
  void run(){
    if(!check_()){stopped_=true;return;}
    // An STA with OLE: the virtual files published for a paste are an OLE data object that Explorer calls into.
    const HRESULT com=OleInitialize(nullptr);
    static std::once_flag windowClass;
    try {std::call_once(windowClass,[]{WNDCLASSW value{};value.lpfnWndProc=windowProcedure;value.hInstance=GetModuleHandleW(nullptr);value.lpszClassName=L"Multitap.Clipboard.Worker.v1";if(!RegisterClassW(&value)&&GetLastError()!=ERROR_CLASS_ALREADY_EXISTS)throw std::runtime_error("Clipboard window class failed");});}catch(...){stopped_=true;if(SUCCEEDED(com))OleUninitialize();return;}
    owner_=CreateWindowExW(0,L"Multitap.Clipboard.Worker.v1",L"Multitap Clipboard",0,0,0,0,0,HWND_MESSAGE,nullptr,GetModuleHandleW(nullptr),this);
    if(!owner_){stopped_=true;if(SUCCEEDED(com))OleUninitialize();return;}
    // Content received from the client is published with owner_; while it
    // still owns the clipboard, a change notification is our own write.
    watch_.writer(owner_);
    while(!stopped_){Json value;bool available=false;{std::lock_guard lock(mutex_);if(stopped_)break;if(resumeDue_)resumePulls();if(!queue_.empty()){value=std::move(queue_.front());queue_.pop_front();available=true;}}
      if(!available){pump(INFINITE);continue;}
      try{clip::clearWriteFailure();receive(value);}catch(const std::exception& failure){const auto id=value.get("requestId").string();const char* reason=value.get("type").string()=="clipboard.manifest"?manifestReason(failure.what()):clip::pullRequestId(id)?pullReason(failure.what()):failureReason(failure.what(),value.get("type").string()=="clipboard.read",limits().extended,limits().scale);noteFailure(value,failure.what(),reason);if(!cancelled_)error(id,reason);cancelReceive();reset();}catch(...){const auto id=value.get("requestId").string();noteFailure(value,"","clipboard_write_failed");if(!cancelled_)error(id,"clipboard_write_failed");cancelReceive();reset();}
      pump(0);
    }
    watch_.close();watch_.writer(nullptr);KillTimer(owner_,1);cancelReceive();reset();closeOffers(true);DestroyWindow(owner_);owner_=nullptr;if(SUCCEEDED(com))OleUninitialize();
  }
};
}
