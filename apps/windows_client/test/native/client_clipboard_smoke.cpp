#include "client_clipboard.h"
#include "clipboard.hpp"
#include "pull.hpp"
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <thread>
#include <mutex>
#include <cstring>
#include <flutter/method_result_functions.h>
#include "../../../../tools/clipboard-e2e-qa/virtual_source.hpp"
#include <shlobj.h>
#include <bcrypt.h>
#include <winioctl.h>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs=std::filesystem;
namespace clip=multitap::clipboard;
using V=flutter::EncodableValue;
using M=flutter::EncodableMap;
namespace {
void requireAt(bool ok,int line){if(!ok)throw std::runtime_error("Client clipboard adapter QA failed at line "+std::to_string(line));}
#define require(ok) requireAt((ok),__LINE__)
// A failed rejection names the line of the check that expected it.
template<class F> void rejectsAt(int line,F operation){bool rejected=false;try{operation();}catch(...){rejected=true;}requireAt(rejected,line);}
#define rejects(...) rejectsAt(__LINE__,__VA_ARGS__)
class Isolated {
 public:
  Isolated(){
    originalStation=GetProcessWindowStation();originalDesktop=GetThreadDesktop(GetCurrentThreadId());
    const auto name=L"MultitapClientClipboardQA_"+std::to_wstring(GetCurrentProcessId());
    station=CreateWindowStationW(name.c_str(),0,WINSTA_ALL_ACCESS,nullptr);require(station&&SetProcessWindowStation(station));
    desktop=CreateDesktopW(L"ClipboardOnly",nullptr,nullptr,0,GENERIC_ALL,nullptr);require(desktop&&SetThreadDesktop(desktop));
    wchar_t actual[256]{};DWORD length=0;require(GetUserObjectInformationW(GetProcessWindowStation(),UOI_NAME,actual,sizeof(actual),&length)&&name==actual&&station!=originalStation);
    owner=CreateWindowExW(0,L"STATIC",L"Own clipboard only",0,0,0,0,0,HWND_MESSAGE,nullptr,GetModuleHandleW(nullptr),nullptr);require(owner!=nullptr);
  }
  ~Isolated(){if(owner)DestroyWindow(owner);SetThreadDesktop(originalDesktop);SetProcessWindowStation(originalStation);if(desktop)CloseDesktop(desktop);if(station)CloseWindowStation(station);}
  HWND owner=nullptr;
 private:HWINSTA station=nullptr,originalStation=nullptr;HDESK desktop=nullptr,originalDesktop=nullptr;
};
void write(const fs::path& path,const std::vector<uint8_t>& bytes){std::ofstream file(path,std::ios::binary);file.write(reinterpret_cast<const char*>(bytes.data()),static_cast<std::streamsize>(bytes.size()));require(bool(file));}
// On-paste captures announce even tiny files; reading their bytes is a separate
// serving call. This uses a substituted clipboard and never calls OleSetClipboard.
void onPasteCapture(const fs::path& root){
  const auto path=root/L"onpaste.bin";write(path,{1,2,3});
  clip::Snapshot board;board.sequence=41;board.owner=reinterpret_cast<HWND>(static_cast<uintptr_t>(0x20));board.files={path};
  multitap::ClientClipboardAccess access;
  access.read=[&](HWND,bool,bool){return board;};access.readFormats=[&](HWND,const clip::ReadOptions&){return board;};
  bool changeDuringAdmission=false;unsigned admissionProbes=0;
  access.sequence=[&]{if(changeDuringAdmission&&++admissionProbes==2)++board.sequence;return board.sequence;};access.owner=[&]{return board.owner;};
  const HWND mine=reinterpret_cast<HWND>(static_cast<uintptr_t>(0x10));
  multitap::ClientClipboardState state(root/L"receive-onpaste",access);
  const auto call=[&](const char* method,M fields=M{}){fields[V("owner")]=V(std::string("qa-onpaste"));return state.Run(method,fields,mine);};
  const auto serve=[&](const char* method,M fields=M{}){fields[V("owner")]=V(std::string("qa-onpaste"));return state.Serve(method,fields,mine);};
  M fields{{V("formats"),V(true)},{V("pull"),V(true)},{V("offerId"),V(std::string("qa-small"))}};
  require(std::get<M>(call("capture",fields)).count(V("offer"))==0);call("release");
  fields[V("onPaste")]=V(true);
  const auto captured=std::get<M>(call("capture",fields));
  require(std::get<bool>(captured.at(V("offer")))&&std::get<std::string>(captured.at(V("format")))=="tree");
  require(state.TakePullEvents().empty());call("release");
  require(std::get<int64_t>(serve("pullOpen",M{{V("offerId"),V(std::string("qa-small"))},{V("index"),V(int64_t(0))},{V("offset"),V(int64_t(0))}}))==3);
  require(std::get<std::vector<uint8_t>>(serve("pullRead",M{{V("length"),V(int32_t(1))}}))==std::vector<uint8_t>({1}));
  // Another copy before the watcher/debounce/new capture runs: the range already admitted remains readable,
  ++board.sequence;board.files={root/L"empty.txt"};
  // One call reads up to a block of chunks (one platform round trip per ~1 MiB): the file's end bounds it, the block caps it.
  rejects([&]{serve("pullRead",M{{V("length"),V(int32_t(clip::formatsChunkBytes*clip::readAheadChunks+1))}});});
  require(std::get<std::vector<uint8_t>>(serve("pullRead",M{{V("length"),V(int32_t(3*clip::formatsChunkBytes))}}))==std::vector<uint8_t>({2,3}));serve("pullClose");
  // and a paste already reading this offer goes on (OfferRegistry::pasteHold): its next file, its next offset. (servedSelection: a copy
  // no paste is reading is expired.)
  require(std::get<int64_t>(serve("pullOpen",M{{V("offerId"),V(std::string("qa-small"))},{V("index"),V(int64_t(0))},{V("offset"),V(int64_t(2))}}))==3);
  require(std::get<std::vector<uint8_t>>(serve("pullRead",M{{V("length"),V(int32_t(1))}}))==std::vector<uint8_t>({3}));serve("pullClose");
  board.files.clear();board.text=L"small text";++board.sequence;
  require(std::get<M>(call("capture",fields)).count(V("offer"))==0);call("release");
  board.text=std::wstring(1024*1024+1,L'a');++board.sequence;fields[V("offerId")]=V(std::string("qa-text"));
  const auto content=std::get<M>(call("capture",fields));
  require(std::get<bool>(content.at(V("offer")))&&std::get<std::string>(content.at(V("format")))=="text");
  // A copy between the two admission samples must not return a stale Reader.
  admissionProbes=0;changeDuringAdmission=true;
  rejects([&]{serve("pullOpen",M{{V("offerId"),V(std::string("qa-text"))},{V("index"),V(int64_t(0))},{V("offset"),V(int64_t(0))}});});
  require(admissionProbes==2);changeDuringAdmission=false;
  call("release");call("closeOffers");fs::remove(path);
}
// Explorer may put the received list back under its own ownership after a
// paste: automatic sharing still treats exactly that list as the peer's. Runs
// on a substituted clipboard (no window station needed).
void pasteKeepsPeerContent(const fs::path& root,const std::vector<fs::path>& sent){
  clip::Snapshot board;multitap::ClientClipboardAccess access;
  const HWND mine=reinterpret_cast<HWND>(static_cast<uintptr_t>(0x10)),explorer=reinterpret_cast<HWND>(static_cast<uintptr_t>(0x20));
  const auto put=[&](HWND window,const std::vector<fs::path>& files){board=clip::Snapshot{};board.owner=window;board.files=files;return ++board.sequence;};
  access.read=[&](HWND,bool,bool){return board;};access.sequence=[&]{return board.sequence;};access.owner=[&]{return board.owner;};
  access.putFiles=[&](HWND window,const std::vector<fs::path>& files,std::optional<DWORD>){return put(window,files);};
  access.checkPublished=[](const std::vector<fs::path>&){return multitap::PublishCheck{true,0,0};};
  multitap::ClientClipboardState state(root/L"receive-paste",access);const std::string scope="qa-paste-scope";
  auto call=[&](const char* method,M fields=M{}){fields[V("owner")]=V(scope);return state.Run(method,fields,mine);};
  const M request{{V("requestId"),V(std::string("qa-paste"))}},automatic{{V("skipOwn"),V(true)}};
  put(explorer,sent);const auto captured=std::get<M>(call("capture"));const auto items=std::get<flutter::EncodableList>(captured.at(V("items")));
  M begin=request;begin[V("format")]=V(std::string("files"));begin[V("items")]=V(items);call("begin",begin);
  for(size_t index=0;index<items.size();index++){
    uint64_t offset=0;const auto size=static_cast<uint64_t>(std::get<int64_t>(std::get<M>(items[index]).at(V("size"))));
    while(offset<size){M source{{V("index"),V(static_cast<int64_t>(index))},{V("offset"),V(static_cast<int64_t>(offset))},{V("length"),V(int32_t(32768))}};
      const auto chunk=std::get<std::vector<uint8_t>>(call("sourceChunk",source));M append=request;append[V("index")]=V(static_cast<int64_t>(index));append[V("offset")]=V(static_cast<int64_t>(offset));append[V("bytes")]=V(chunk);call("append",append);offset+=chunk.size();}
    M finish=request;finish[V("index")]=V(static_cast<int64_t>(index));finish[V("digest")]=call("sourceDigest",{{V("index"),V(static_cast<int64_t>(index))}});call("finish",finish);
  }
  call("commit",request);call("release");const auto received=board.files;require(board.owner==mine&&received.size()==sent.size());
  put(explorer,received);require(std::get<M>(call("capture",automatic)).count(V("own"))==1);call("release");
  put(explorer,{received[0]});require(std::get<M>(call("capture",automatic)).count(V("own"))==0);call("release");
  // A manual send is the user's explicit choice: always the content itself.
  put(explorer,received);require(std::get<M>(call("capture")).count(V("own"))==0);call("release");
  require(clip::expireFiles(root/L"receive-paste",received));
  for(const auto& entry:fs::directory_iterator(root/L"receive-paste")){require(entry.is_regular_file()&&entry.path().filename().wstring().rfind(L"completed-",0)==0);fs::remove(entry.path());}
  fs::remove(root/L"receive-paste");
}
// A copy made in the VM that is still arriving claims this PC's clipboard (emptied, ours) so that a paste made meanwhile finds nothing
// instead of the older content; the arriving content replaces it. Best effort and only for content that takes long: files, trees, images.
void claimBeforeCommit(const fs::path& root){
  clip::Snapshot board;multitap::ClientClipboardAccess access;DWORD counter=900;std::optional<DWORD> publishedExpected;bool refuse=false;
  const HWND mine=reinterpret_cast<HWND>(static_cast<uintptr_t>(0x10)),user=reinterpret_cast<HWND>(static_cast<uintptr_t>(0x20));
  const auto set=[&](HWND window){board=clip::Snapshot{};board.owner=window;return board.sequence=++counter;};
  access.read=[&](HWND,bool,bool){return board;};access.readFormats=[&](HWND,const clip::ReadOptions&){return board;};
  access.sequence=[&]{return board.sequence;};access.owner=[&]{return board.owner;};
  access.claim=[&](HWND window,std::optional<DWORD> expected){if(refuse)throw std::runtime_error("clipboard_busy");if(expected&&*expected!=board.sequence)throw std::runtime_error("clipboard_changed");return set(window);};
  access.putText=[&](HWND window,const std::wstring& text,std::optional<DWORD> expected){publishedExpected=expected;const auto sequence=set(window);board.text=text;return sequence;};
  access.putFiles=[&](HWND window,const std::vector<fs::path>& files,std::optional<DWORD> expected){publishedExpected=expected;const auto sequence=set(window);board.files=files;return sequence;};
  access.checkPublished=[](const std::vector<fs::path>&){return multitap::PublishCheck{true,0,0};};
  multitap::ClientClipboardState state(root/L"receive-claim",access);const std::string scope="qa-claim-scope";
  auto call=[&](const char* method,M fields=M{}){fields[V("owner")]=V(scope);return state.Run(method,fields,mine);};
  const M request{{V("requestId"),V(std::string("qa-claim"))}};
  const auto claimed=[&]{return std::get<bool>(std::get<M>(call("claim",request)).at(V("claimed")));};
  const auto beginFiles=[&]{
    M begin=request;begin[V("format")]=V(std::string("files"));
    begin[V("items")]=V(flutter::EncodableList{V(M{{V("name"),V(std::string("a.bin"))},{V("size"),V(int64_t(3))}})});call("begin",begin);
  };
  const auto finishFiles=[&]{
    M append=request;append[V("index")]=V(int64_t(0));append[V("offset")]=V(int64_t(0));append[V("bytes")]=V(std::vector<uint8_t>{1,2,3});call("append",append);
    M finish=request;finish[V("index")]=V(int64_t(0));
    finish[V("digest")]=V(std::string("039058c6f2c0cb492c533b0a4d14ef77cc0f78abccced5287d84a1a2011cfb81"));call("finish",finish);
  };
  // 1. Old content on the clipboard; files start arriving; the claim empties it; the commit publishes over the claim.
  set(user);board.text=L"older text";publishedExpected.reset();
  beginFiles();
  require(claimed());
  require(board.owner==mine&&!board.text&&board.files.empty());
  const DWORD claimedSequence=board.sequence;
  finishFiles();call("commit",request);
  require(publishedExpected&&*publishedExpected==claimedSequence);   // the publish checks the clipboard is still the claim
  require(board.files.size()==1&&board.owner==mine);call("release");
  // 2. The user copied something on this PC after the transfer began: nothing is claimed and that copy stays.
  set(user);board.text=L"older text";beginFiles();
  set(user);board.text=L"copied meanwhile";
  require(!claimed());require(board.text&&*board.text==L"copied meanwhile"&&board.owner==user);
  call("release");
  // 3. The platform refuses (busy): the transfer is not affected, the old content stays.
  set(user);board.text=L"older text";beginFiles();refuse=true;
  require(!claimed());require(board.text&&*board.text==L"older text");refuse=false;call("release");
  // 4. Text arrives in one piece: never claimed.
  set(user);board.text=L"older text";
  M text=request;text[V("format")]=V(std::string("text"));text[V("items")]=V(flutter::EncodableList{V(M{{V("size"),V(int64_t(3))}})});call("begin",text);
  require(!claimed());require(board.text&&*board.text==L"older text");call("release");
  // 5. A claim with no transfer in progress is refused as a request error, never as a silent success.
  rejects([&]{call("claim",request);});
  for(const auto& entry:fs::directory_iterator(root/L"receive-claim"))fs::remove_all(entry.path());
  fs::remove(root/L"receive-claim");
}// Plain text and flat file lists are not the formats "Outgoing"/"Incoming" objects, but a formats pair moves them in the same
// 45 KiB chunks as everything else (a stop-and-wait pair in 32 KiB). An adapter that refuses 45 KiB for both fails every
// file above 32 KiB and every text above 32 KiB as clipboard_transfer_failed (found by tools/clipboard-e2e-qa).
void flatChunkSizes(const fs::path& root){
  clip::Snapshot board;multitap::ClientClipboardAccess access;DWORD counter=700;
  const HWND mine=reinterpret_cast<HWND>(static_cast<uintptr_t>(0x10));
  access.read=[&](HWND,bool,bool){return board;};access.readFormats=[&](HWND,const clip::ReadOptions&){return board;};
  access.sequence=[&]{return board.sequence;};access.owner=[&]{return board.owner;};
  access.putText=[&](HWND window,const std::wstring& text,std::optional<DWORD>){board=clip::Snapshot{};board.owner=window;board.text=text;return board.sequence=++counter;};
  access.putFiles=[&](HWND window,const std::vector<fs::path>& files,std::optional<DWORD>){board=clip::Snapshot{};board.owner=window;board.files=files;return board.sequence=++counter;};
  access.checkPublished=[](const std::vector<fs::path>&){return multitap::PublishCheck{true,0,0};};
  multitap::ClientClipboardState state(root/L"receive-flat",access);const std::string scope="qa-flat-scope";
  auto call=[&](const char* method,M fields=M{}){fields[V("owner")]=V(scope);return state.Run(method,fields,mine);};
  const M request{{V("requestId"),V(std::string("qa-flat"))}};
  // The captured content goes to the receiving side of the same adapter in formats-sized chunks (sourceChunk -> append).
  const auto transfer=[&](const char* expectedFormat){
    const M wantFormats{{V("formats"),V(true)}};
    const auto captured=std::get<M>(call("capture",wantFormats));require(std::get<std::string>(captured.at(V("format")))==expectedFormat);
    const auto items=std::get<flutter::EncodableList>(captured.at(V("items")));
    M begin=request;begin[V("format")]=V(std::string(expectedFormat));begin[V("items")]=V(items);call("begin",begin);
    for(size_t index=0;index<items.size();index++){
      uint64_t offset=0;const auto size=static_cast<uint64_t>(std::get<int64_t>(std::get<M>(items[index]).at(V("size"))));
      while(offset<size){
        const auto length=static_cast<int32_t>(std::min<uint64_t>(clip::formatsChunkBytes,size-offset));
        M source{{V("index"),V(static_cast<int64_t>(index))},{V("offset"),V(static_cast<int64_t>(offset))},{V("length"),V(length)}};
        const auto chunk=std::get<std::vector<uint8_t>>(call("sourceChunk",source));require(chunk.size()==static_cast<size_t>(length));
        M append=request;append[V("index")]=V(static_cast<int64_t>(index));append[V("offset")]=V(static_cast<int64_t>(offset));append[V("bytes")]=V(chunk);call("append",append);offset+=chunk.size();
      }
      M finish=request;finish[V("index")]=V(static_cast<int64_t>(index));finish[V("digest")]=call("sourceDigest",{{V("index"),V(static_cast<int64_t>(index))}});call("finish",finish);
    }
    call("commit",request);call("release");
  };
  const std::wstring text(100000,L'x');
  board=clip::Snapshot{};board.owner=reinterpret_cast<HWND>(static_cast<uintptr_t>(0x20));board.text=text;board.sequence=1;
  transfer("text");require(board.text==text&&board.owner==mine);
  std::vector<uint8_t> first(100000),second(clip::formatsChunkBytes+1);
  for(size_t i=0;i<first.size();++i)first[i]=uint8_t(i*7);for(size_t i=0;i<second.size();++i)second[i]=uint8_t(i*13+1);
  fs::create_directories(root/L"flat-source");write(root/L"flat-source"/L"a.bin",first);write(root/L"flat-source"/L"b.bin",second);
  board=clip::Snapshot{};board.owner=reinterpret_cast<HWND>(static_cast<uintptr_t>(0x20));board.files={root/L"flat-source"/L"a.bin",root/L"flat-source"/L"b.bin"};board.sequence=2;
  transfer("files");require(board.files.size()==2&&board.owner==mine);
  for(size_t i=0;i<2;++i){clip::FileSource received(board.files[i]);std::vector<uint8_t> got;for(;;){const auto part=received.next();if(part.empty())break;got.insert(got.end(),part.begin(),part.end());}require(got==(i==0?first:second));}
  // A chunk above the formats size is still refused (the bound moved to 45 KiB, it did not disappear).
  board=clip::Snapshot{};board.owner=reinterpret_cast<HWND>(static_cast<uintptr_t>(0x20));board.files={root/L"flat-source"/L"a.bin"};board.sequence=3;
  call("capture",M{{V("formats"),V(true)}});
  rejects([&]{call("sourceChunk",M{{V("index"),V(int64_t(0))},{V("offset"),V(int64_t(0))},{V("length"),V(int32_t(clip::formatsChunkBytes+1))}});});
  call("release");
  const auto expired=board.files;(void)expired;
  fs::remove_all(root/L"flat-source");
  for(const auto& entry:fs::directory_iterator(root/L"receive-flat"))fs::remove_all(entry.path());
  fs::remove(root/L"receive-flat");
}// The formats profile through the production adapter on a substituted clipboard (no window station):
// rich text, an image and a folder tree captured, streamed in 45 KiB chunks and published whole.
void formatsRoundTrip(const fs::path& root){
  clip::Snapshot board;multitap::ClientClipboardAccess access;DWORD counter=900;
  const HWND mine=reinterpret_cast<HWND>(static_cast<uintptr_t>(0x10)),explorer=reinterpret_cast<HWND>(static_cast<uintptr_t>(0x20));
  access.read=[&](HWND,bool,bool){return board;};access.readFormats=[&](HWND,const clip::ReadOptions&){return board;};
  access.sequence=[&]{return board.sequence;};access.owner=[&]{return board.owner;};
  access.publishers.rich=[&](HWND window,const std::wstring& text,const std::vector<uint8_t>* html,const std::vector<uint8_t>* rtf,std::optional<DWORD>){board=clip::Snapshot{};board.owner=window;board.text=text;if(html)board.html=*html;if(rtf)board.rtf=*rtf;return board.sequence=++counter;};
  access.publishers.image=[&](HWND window,const clip::Image& image,std::optional<DWORD>){board=clip::Snapshot{};board.owner=window;board.image=image;return board.sequence=++counter;};
  access.publishers.paths=[&](HWND window,const std::vector<fs::path>& paths,std::optional<DWORD>){board=clip::Snapshot{};board.owner=window;board.files=paths;return board.sequence=++counter;};
  multitap::ClientClipboardState state(root/L"receive-formats",access);const std::string scope="qa-formats-scope";
  auto call=[&](const char* method,M fields=M{}){fields[V("owner")]=V(scope);return state.Run(method,fields,mine);};
  const M request{{V("requestId"),V(std::string("qa-formats"))}},wantFormats{{V("formats"),V(true)}};
  const auto transfer=[&](const M& captured){
    const auto format=std::get<std::string>(captured.at(V("format")));const auto items=std::get<flutter::EncodableList>(captured.at(V("items")));
    M begin=request;begin[V("format")]=V(format);begin[V("items")]=V(items);call("begin",begin);
    int64_t ordinal=0;
    for(const auto& value:items){
      const auto& item=std::get<M>(value);const auto kind=item.find(V("kind"));
      if(kind!=item.end()&&std::get<std::string>(kind->second)=="dir")continue;  // folders carry no data
      const auto size=static_cast<uint64_t>(std::get<int64_t>(item.at(V("size"))));uint64_t offset=0;
      while(offset<size){M source{{V("index"),V(ordinal)},{V("offset"),V(static_cast<int64_t>(offset))},{V("length"),V(int32_t(46080))}};
        const auto chunk=std::get<std::vector<uint8_t>>(call("sourceChunk",source));require(!chunk.empty()&&chunk.size()<=46080);
        M append=request;append[V("index")]=V(ordinal);append[V("offset")]=V(static_cast<int64_t>(offset));append[V("bytes")]=V(chunk);call("append",append);offset+=chunk.size();}
      M finish=request;finish[V("index")]=V(ordinal);finish[V("digest")]=call("sourceDigest",{{V("index"),V(ordinal)}});call("finish",finish);++ordinal;
    }
    call("commit",request);call("release");
  };
  const auto htmlFormat=[](const std::string& fragment){
    const std::string prefix="<html><body><!--StartFragment-->",suffix="<!--EndFragment--></body></html>";
    const auto header=[&](size_t a,size_t b,size_t c,size_t d){char buffer[256];snprintf(buffer,sizeof(buffer),"Version:0.9\r\nStartHTML:%010zu\r\nEndHTML:%010zu\r\nStartFragment:%010zu\r\nEndFragment:%010zu\r\n",a,b,c,d);return std::string(buffer);};
    const size_t h=header(0,0,0,0).size(),start=h+prefix.size(),end=start+fragment.size();return header(h,end+suffix.size(),start,end)+prefix+fragment+suffix;};
  // Rich text.
  const std::string html=htmlFormat("<b>한글</b>"),rtf="{\\rtf1 x}";
  board=clip::Snapshot{};board.owner=explorer;board.sequence=++counter;board.text=L"한글 rich";board.html=std::vector<uint8_t>(html.begin(),html.end());board.rtf=std::vector<uint8_t>(rtf.begin(),rtf.end());
  const auto richCapture=std::get<M>(call("capture",wantFormats));require(std::get<std::string>(richCapture.at(V("format")))=="richtext");require(std::get<flutter::EncodableList>(richCapture.at(V("items"))).size()==2);  // text + html; RTF is never sent
  const auto rich=board;transfer(richCapture);
  require(board.owner==mine&&board.text==rich.text&&board.html==clip::sanitizeHtmlFormat(*rich.html)&&!board.rtf);
  require(std::get<M>(call("capture",M{{V("skipOwn"),V(true)},{V("formats"),V(true)}})).count(V("own"))==1);call("release");
  // Without the profile the same clipboard is plain text only.
  board=rich;board.owner=explorer;require(std::get<std::string>(std::get<M>(call("capture")).at(V("format")))=="text");call("release");
  // An image.
  std::vector<uint8_t> png(120000);for(size_t i=0;i<png.size();++i)png[i]=uint8_t(i*7);png[0]=0x89;png[1]='P';png[2]='N';png[3]='G';
  board=clip::Snapshot{};board.owner=explorer;board.sequence=++counter;board.image=clip::Image{png,200,100};
  const auto imageCapture=std::get<M>(call("capture",wantFormats));require(std::get<std::string>(imageCapture.at(V("format")))=="image");
  {const auto items=std::get<flutter::EncodableList>(imageCapture.at(V("items")));const auto& item=std::get<M>(items.at(0));require(std::get<int64_t>(item.at(V("width")))==200&&std::get<int64_t>(item.at(V("height")))==100&&std::get<int64_t>(item.at(V("size")))==120000);}
  transfer(imageCapture);require(board.owner==mine&&board.image&&board.image->png==png&&board.image->width==200&&board.image->height==100);
  // The same clipboard without the profile is not text or files.
  board=clip::Snapshot{};board.owner=explorer;board.image=clip::Image{png,200,100};rejects([&]{call("capture");});call("release");
  // A folder tree, including an empty folder; a link is not part of it (none created here: the scan counts them natively).
  const auto source=root/L"tree-source";fs::create_directories(source/L"Docs"/L"Empty");fs::create_directories(source/L"Docs"/L"Sub");
  std::vector<uint8_t> big(100001);for(size_t i=0;i<big.size();++i)big[i]=uint8_t(i*13);write(source/L"Docs"/L"big.bin",big);write(source/L"Docs"/L"Sub"/L"한글.txt",{'h','i'});write(source/L"loose.txt",{'l'});
  board=clip::Snapshot{};board.owner=explorer;board.sequence=++counter;board.files={source/L"Docs",source/L"loose.txt"};
  rejects([&]{call("capture");});call("release");  // a folder is refused without the profile
  const auto treeCapture=std::get<M>(call("capture",wantFormats));require(std::get<std::string>(treeCapture.at(V("format")))=="tree"&&std::get<int64_t>(treeCapture.at(V("tops")))==2&&std::get<int64_t>(treeCapture.at(V("skipped")))==0);
  transfer(treeCapture);
  require(board.owner==mine&&board.files.size()==2);
  const auto docs=board.files[0].filename()==L"Docs"?board.files[0]:board.files[1];
  require(fs::is_directory(docs/L"Empty")&&fs::is_directory(docs/L"Sub")&&fs::file_size(docs/L"big.bin")==big.size()&&fs::file_size(docs/L"Sub"/L"한글.txt")==2);
  {std::ifstream in(docs/L"big.bin",std::ios::binary);std::vector<uint8_t> got((std::istreambuf_iterator<char>(in)),std::istreambuf_iterator<char>());require(got==big);}
  require(fs::exists(docs/L"big.bin:Zone.Identifier"));
  require(std::get<M>(call("capture",M{{V("skipOwn"),V(true)},{V("formats"),V(true)}})).count(V("own"))==1);call("release");  // our own published tree is not sent back
  // A hostile tree path is refused before anything is created.
  M hostile=request;hostile[V("format")]=V(std::string("tree"));hostile[V("items")]=V(flutter::EncodableList{V(M{{V("size"),V(int64_t(1))},{V("kind"),V(std::string("file"))},{V("name"),V(std::string("../evil"))}})});
  rejects([&]{call("begin",hostile);});call("release");
  fs::remove_all(root/L"receive-formats");fs::remove_all(source);
}
HWND messageWindow(const wchar_t* name){const HWND made=CreateWindowExW(0,L"STATIC",name,0,0,0,0,0,HWND_MESSAGE,nullptr,GetModuleHandleW(nullptr),nullptr);require(made!=nullptr);return made;}
// The PC copy the desktop pastes must still be the copy selected. Windows moves the clipboard's number without a new copy (and the same
// files can be copied again): then what the clipboard names now decides. The file-serving side reads it with a window of its own (the
// real read refuses no window) and leaves content this process published unread (ReadOptions::foreignOnly). Another copy is expired.
void servedSelection(const fs::path& root){
  const auto source=root/L"served-source";fs::create_directories(source/L"Big");
  // Above the 256 entries of an eager list: announced without its list (deferred) and walked when the desktop pastes.
  for(int i=0;i<260;++i)write(source/L"Big"/(L"f"+std::to_wstring(i)+L".txt"),{uint8_t('a'+i%20)});
  write(source/L"small.bin",{7,8,9});
  struct Windows{HWND clipboard,serving;~Windows(){DestroyWindow(clipboard);DestroyWindow(serving);}} windows{messageWindow(L"QA clipboard thread"),messageWindow(L"QA file-serving thread")};
  clip::Snapshot board;multitap::ClientClipboardAccess access;std::vector<bool> servingReads;  // ReadOptions::foreignOnly of each read the serving side made
  // Like clipboard::read: no window, no clipboard.
  const auto open=[](HWND owner){if(!owner||!IsWindow(owner))throw std::runtime_error("clipboard_owner_unavailable");};
  access.read=[&](HWND owner,bool,bool){open(owner);if(owner==windows.serving)servingReads.push_back(false);return board;};
  access.readFormats=[&](HWND owner,const clip::ReadOptions& options){open(owner);if(owner==windows.serving)servingReads.push_back(options.foreignOnly);return board;};
  access.sequence=[&]{return board.sequence;};access.owner=[&]{return board.owner;};
  multitap::ClientClipboardState state(root/L"served-state",access);const std::string scope="qa-served";
  const auto call=[&](const char* method,M fields=M{}){fields[V("owner")]=V(scope);return state.Run(method,fields,windows.clipboard);};
  const auto serve=[&](const char* method,M fields=M{}){fields[V("owner")]=V(scope);return state.Serve(method,fields,windows.serving);};
  const auto capture=[&](const char* offerId,const std::vector<fs::path>& files){
    board.owner=reinterpret_cast<HWND>(static_cast<uintptr_t>(0x20));board.files=files;++board.sequence;  // Explorer's copy
    const auto captured=std::get<M>(call("capture",M{{V("formats"),V(true)},{V("pull"),V(true)},{V("onPaste"),V(true)},{V("deferred"),V(true)},{V("offerId"),V(std::string(offerId))}}));
    call("release");return captured;
  };
  const auto walk=[&](const char* offerId){return std::get<M>(serve("manifestWalk",M{{V("offerId"),V(std::string(offerId))},{V("walk"),V(std::string("qa-walk"))}}));};
  const auto openFirst=[&](const char* offerId){return std::get<int64_t>(serve("pullOpen",M{{V("offerId"),V(std::string(offerId))},{V("index"),V(int64_t(0))},{V("offset"),V(int64_t(0))}}));};
  // A deferred copy renumbered with the same paths: the paste's walk goes on (the clipboard read once).
  require(std::get<bool>(capture("qa-deferred",{source/L"Big"}).at(V("deferred"))));
  ++board.sequence;
  require(std::get<flutter::EncodableList>(walk("qa-deferred").at(V("items"))).size()==261&&servingReads.size()==1);
  // A deferred copy after another copy: expired.
  capture("qa-deferred-gone",{source/L"Big"});board.files={source/L"small.bin"};++board.sequence;
  rejects([&]{walk("qa-deferred-gone");});
  // A copy that cannot be walked (its file has gone) is announced as well: refused here, it would leave an older one to be pasted in the
  // desktop. The paste is told why.
  require(std::get<bool>(capture("qa-unreadable",{source/L"not there.txt"}).at(V("deferred"))));
  {std::string reason;try{walk("qa-unreadable");}catch(const std::exception& failure){reason=failure.what();}require(reason=="clipboard_selected_file_unavailable");}
  // A listed copy that no paste reads yet, renumbered with the same paths: its file opens.
  require(capture("qa-listed",{source/L"small.bin"}).count(V("deferred"))==0);
  ++board.sequence;
  require(openFirst("qa-listed")==3&&std::get<std::vector<uint8_t>>(serve("pullRead",M{{V("length"),V(int32_t(3))}}))==std::vector<uint8_t>({7,8,9}));serve("pullClose");
  // A listed copy after another copy: expired.
  capture("qa-listed-gone",{source/L"small.bin"});board.files={source/L"Big"};++board.sequence;
  rejects([&]{openFirst("qa-listed-gone");});
  // Each of those reads was the serving side's, and asked to leave this process's own content unread.
  require(servingReads.size()==4);for(const bool foreign:servingReads)require(foreign);
  call("closeOffers");fs::remove_all(root/L"served-state");fs::remove_all(source);
}
// file-drop-v1: files dropped on the picture are walked and read like a copy that is pasted, whatever the clipboard holds, and end apart
// from the copies.
std::string sha256Of(const std::vector<uint8_t>& bytes);
void droppedFiles(const fs::path& root){
  const auto source=root/L"dropped-source";fs::create_directories(source/L"폴더"/L"빈 폴더");
  write(source/L"폴더"/L"안쪽.txt",{'a','b','c'});write(source/L"한 파일.bin",{1,2,3,4});
  clip::Snapshot board;board.owner=reinterpret_cast<HWND>(static_cast<uintptr_t>(0x20));board.sequence=7;multitap::ClientClipboardAccess access;int reads=0;
  access.read=[&](HWND,bool,bool){++reads;return board;};access.readFormats=[&](HWND,const clip::ReadOptions&){++reads;return board;};
  access.sequence=[&]{return board.sequence;};access.owner=[&]{return board.owner;};
  const HWND window=messageWindow(L"QA drops");
  {
    multitap::ClientClipboardState state(root/L"dropped-state",access);std::string scope="qa-drops";
    const auto call=[&](const char* method,M fields=M{}){fields[V("owner")]=V(scope);return state.Run(method,fields,window);};
    const auto serve=[&](const char* method,M fields=M{}){fields[V("owner")]=V(scope);return state.Serve(method,fields,window);};
    const auto keep=[&](const std::string& id,int64_t token){state.Pull("keepDrop",M{{V("owner"),V(scope)},{V("offerId"),V(id)},{V("token"),V(token)}});};
    const auto walk=[&](const std::string& id){return std::get<M>(serve("manifestWalk",M{{V("offerId"),V(id)},{V("walk"),V("walk-"+id)}}));};
    const auto openAt=[&](const std::string& id,int64_t index){return std::get<int64_t>(serve("pullOpen",M{{V("offerId"),V(id)},{V("index"),V(index)},{V("offset"),V(int64_t(0))}}));};
    const auto token=state.HoldDrop({source/L"폴더",source/L"한 파일.bin"});
    rejects([&]{keep("drop-0",token);});rejects([&]{keep("pullc-1",token);});rejects([&]{keep("drop-1",token+1);});
    keep("drop-1",token);rejects([&]{keep("drop-2",token);});  // one name for one drop
    const auto listed=walk("drop-1");const auto items=std::get<flutter::EncodableList>(listed.at(V("items")));
    require(items.size()==4&&std::get<int64_t>(listed.at(V("tops")))==2);
    size_t inside=99,ordinal=0;for(const auto& value:items){const auto& item=std::get<M>(value);if(std::get<std::string>(item.at(V("kind")))!="file")continue;if(std::get<std::string>(item.at(V("name")))=="폴더/안쪽.txt")inside=ordinal;++ordinal;}
    require(ordinal==2&&inside<2);
    // Something is copied on this PC meanwhile: the copies that wait leave, the drop stays and its files open.
    board.sequence=8;require(std::get<flutter::EncodableList>(call("dropOffers")).empty());
    require(openAt("drop-1",int64_t(inside))==3&&std::get<std::vector<uint8_t>>(serve("pullRead",M{{V("length"),V(int32_t(3))}}))==std::vector<uint8_t>({'a','b','c'}));serve("pullClose");
    require(reads==0);  // nothing of it asked the clipboard
    // One the desktop did not take is over; the others go on.
    const auto other=state.HoldDrop({source/L"한 파일.bin"});keep("drop-2",other);
    state.Pull("releaseDrop",M{{V("owner"),V(scope)},{V("offerId"),V(std::string("drop-1"))}});rejects([&]{walk("drop-1");});rejects([&]{openAt("drop-1",0);});
    require(std::get<flutter::EncodableList>(walk("drop-2").at(V("items"))).size()==1&&openAt("drop-2",0)==4);serve("pullClose");
    // The latest few that nobody named, and the latest few offers.
    constexpr int most=int(clip::maxKeptDrops);
    std::vector<int64_t> held;for(int i=0;i<=most;++i)held.push_back(state.HoldDrop({source/L"한 파일.bin"}));
    rejects([&]{keep("drop-3",held[0]);});for(int i=1;i<=most;++i)keep("drop-"+std::to_string(2+i),held[size_t(i)]);
    require(openAt("drop-2",0)==4);serve("pullClose");  // being read, it stays although it is the oldest
    rejects([&]{walk("drop-3");});for(int i=2;i<=most;++i)walk("drop-"+std::to_string(2+i));
    // The next session on this window counts from one again.
    call("closeOffers");rejects([&]{walk("drop-6");});scope="qa-drops-next";
    keep("drop-1",state.HoldDrop({source/L"폴더"}));require(std::get<flutter::EncodableList>(walk("drop-1").at(V("items"))).size()==3);
    // Gone since it was dropped: the list says so, as for a copy.
    keep("drop-2",state.HoldDrop({source/L"없음.txt"}));rejects([&]{walk("drop-2");});
    call("closeOffers");
  }
  DestroyWindow(window);fs::remove_all(root/L"dropped-state");fs::remove_all(source);
}
// file-drag-v1: files dragged out of a desktop's picture are an offer for a drag of this PC, never on the clipboard; their list and
// their bytes are asked for when something reads them, and with real paths only for a small set, once the button was let go of.
void draggedFiles(const fs::path& root){
  clip::Snapshot board;board.owner=reinterpret_cast<HWND>(static_cast<uintptr_t>(0x20));board.sequence=7;multitap::ClientClipboardAccess access;int reads=0;
  access.read=[&](HWND,bool,bool){++reads;return board;};access.readFormats=[&](HWND,const clip::ReadOptions&){++reads;return board;};
  access.sequence=[&]{return board.sequence;};access.owner=[&]{return board.owner;};
  const HWND window=messageWindow(L"QA drags");const std::vector<uint8_t> bytes{'d','r','a','g'};
  const auto entry=[](const char* kind,const char* name,int64_t size){return V(M{{V("size"),V(size)},{V("kind"),V(std::string(kind))},{V("name"),V(std::string(name))},{V("attrs"),V(int64_t(32))},{V("mtime"),V(int64_t(1700000001000))}});};
  const flutter::EncodableList list{entry("dir","\xED\x8F\xB4\xEB\x8D\x94",0),entry("file","\xED\x8F\xB4\xEB\x8D\x94/\xEC\x95\x88.txt",4),entry("file","empty.txt",0)};
  {
    multitap::ClientClipboardState state(root/L"dragged-state",access);const std::string scope="qa-drags";
    const auto keep=[&](const std::string& id,const std::string& owner){state.Pull("keepDrag",M{{V("owner"),V(owner)},{V("offerId"),V(id)},{V("prefetchDepth"),V(int64_t(4))},{V("desktop"),V(std::string("First-PC"))}});};
    const auto release=[&](const std::string& id){state.Pull("releaseDrag",M{{V("owner"),V(scope)},{V("offerId"),V(id)}});};
    const auto next=[&](const std::string& kind)->std::optional<multitap::PullEvent>{
      for(int i=0;i<400;++i){for(const auto& event:state.TakePullEvents())if(event.kind==kind)return event;Sleep(5);}return std::nullopt;};
    rejects([&]{keep("drop-1",scope);});rejects([&]{keep("pullc-1",scope);});rejects([&]{keep("grab-0",scope);});rejects([&]{keep("grab-1","");});
    require(!state.DragOffer(scope,"grab-1").offer);
    keep("grab-1",scope);
    // A drag of one session is not another's, and nothing is asked for a drag that only passes by.
    require(!state.DragOffer("qa-other","grab-1").offer&&!state.DragOffer(scope,"grab-2").offer);
    const auto given=state.DragOffer(scope,"grab-1");require(given.offer&&given.real&&!given.offer->used()&&state.TakePullEvents().empty());
    require(!given.real([]{return false;}));  // no list, no real paths
    std::string told="not told";std::thread waits([&]{told=given.offer->awaitList(std::chrono::milliseconds(5000));});
    const auto asked=next("manifest");
    if(asked)state.Pull("manifestDeliver",M{{V("owner"),V(scope)},{V("offerId"),V(asked->offerId)},{V("items"),V(list)}});
    waits.join();require(asked&&asked->offerId=="grab-1"&&told.empty());
    std::atomic<bool> held{true};const auto files=given.real([&]{return held.load();});require(files&&files->id()=="grab-1"&&files->realFiles());
    // The drag reads the same offer from now on.
    require(state.DragOffer(scope,"grab-1").offer==files);
    IDataObject* data=files->dataObject();require(data!=nullptr);
    FORMATETC drop{CF_HDROP,nullptr,DVASPECT_CONTENT,-1,TYMED_HGLOBAL};STGMEDIUM medium{};
    require(FAILED(data->GetData(&drop,&medium))&&state.TakePullEvents().empty());  // the button is still held
    held=false;HRESULT result=E_FAIL;std::vector<fs::path> paths;
    std::thread reader([&]{(void)OleInitialize(nullptr);result=data->GetData(&drop,&medium);
      if(SUCCEEDED(result)){const auto dropped=static_cast<HDROP>(medium.hGlobal);wchar_t path[MAX_PATH]{};for(UINT i=0,n=DragQueryFileW(dropped,0xFFFFFFFF,nullptr,0);i<n;++i){DragQueryFileW(dropped,i,path,MAX_PATH);paths.push_back(path);}ReleaseStgMedium(&medium);}OleUninitialize();});
    const auto wanted=next("request");
    if(wanted){
      state.Pull("pullData",M{{V("owner"),V(scope)},{V("rangeId"),V(int64_t(wanted->rangeId))},{V("offset"),V(int64_t(0))},{V("bytes"),V(bytes)}});
      state.Pull("pullEnd",M{{V("owner"),V(scope)},{V("rangeId"),V(int64_t(wanted->rangeId))},{V("digest"),V(sha256Of(bytes))}});
      if(const auto more=next("request"))state.Pull("pullEnd",M{{V("owner"),V(scope)},{V("rangeId"),V(int64_t(more->rangeId))},{V("digest"),V(sha256Of({}))}});
    }
    reader.join();require(wanted&&wanted->offerId=="grab-1"&&SUCCEEDED(result)&&paths.size()==2);
    for(const auto& path:paths){if(path.filename()==L"empty.txt")require(fs::file_size(path)==0);
      else{std::ifstream in(path/L"\uC548.txt",std::ios::binary);const std::vector<uint8_t> got((std::istreambuf_iterator<char>(in)),std::istreambuf_iterator<char>());require(got==bytes);}}
    data->Release();
    require(reads==0);  // the clipboard has no part in it
    // Nothing took it: it is over, for whoever still holds it too.
    release("grab-1");release("grab-1");require(!state.DragOffer(scope,"grab-1").offer);
    // The latest few are kept; one whose session ended is over.
    constexpr int most=int(clip::maxLiveDrops);for(int i=2;i<=most+2;++i)keep("grab-"+std::to_string(i),scope);
    require(!state.DragOffer(scope,"grab-2").offer&&state.DragOffer(scope,"grab-3").offer&&state.DragOffer(scope,"grab-"+std::to_string(most+2)).offer);
    keep("grab-1","qa-next");const auto old=state.DragOffer(scope,"grab-6").offer;
    M closing;closing[V("owner")]=V(scope);state.Run("closeOffers",closing,window);
    require(!state.DragOffer(scope,"grab-6").offer&&old&&!old->awaitList(std::chrono::milliseconds(500)).empty()&&state.DragOffer("qa-next","grab-1").offer);
  }
  DestroyWindow(window);fs::remove_all(root/L"dragged-state");
}
// desktop-drag-v1: files dragged out of one desktop's window and dropped on another's. The second session's drop is the first one's offer:
// its list and its bytes are asked of the first desktop only when the second one reads them, whatever the clipboard holds.
void handedFiles(const fs::path& root){
  clip::Snapshot board;board.owner=reinterpret_cast<HWND>(static_cast<uintptr_t>(0x20));board.sequence=7;multitap::ClientClipboardAccess access;int reads=0;
  access.read=[&](HWND,bool,bool){++reads;return board;};access.readFormats=[&](HWND,const clip::ReadOptions&){++reads;return board;};
  access.sequence=[&]{return board.sequence;};access.owner=[&]{return board.owner;};
  const HWND window=messageWindow(L"QA handed");const std::vector<uint8_t> bytes{'h','a','n','d','e','d'};
  const auto entry=[](const char* kind,const char* name,int64_t size){return V(M{{V("size"),V(size)},{V("kind"),V(std::string(kind))},{V("name"),V(std::string(name))},{V("attrs"),V(int64_t(32))},{V("mtime"),V(int64_t(1700000001000))}});};
  const flutter::EncodableList list{entry("dir","\xED\x8F\xB4\xEB\x8D\x94",0),entry("file","\xED\x8F\xB4\xEB\x8D\x94/\xEC\x95\x88.txt",6)};
  {
    auto first=std::make_unique<multitap::ClientClipboardState>(root/L"handed-first",access);multitap::ClientClipboardState second(root/L"handed-second",access);
    const std::string from="qa-first",to="qa-second";
    const auto next=[&](const std::string& kind)->std::optional<multitap::PullEvent>{
      for(int i=0;i<400;++i){for(const auto& event:first->TakePullEvents())if(event.kind==kind)return event;Sleep(5);}return std::nullopt;};
    const auto drag=[&](const std::string& id){first->Pull("keepDrag",M{{V("owner"),V(from)},{V("offerId"),V(id)},{V("prefetchDepth"),V(int64_t(4))},{V("desktop"),V(std::string("First-PC"))}});return first->DragOffer(from,id).offer;};
    const auto keep=[&](const std::string& id,int64_t token){second.Pull("keepDrop",M{{V("owner"),V(to)},{V("offerId"),V(id)},{V("token"),V(token)}});};
    const auto serve=[&](const char* method,M fields=M{}){fields[V("owner")]=V(to);return second.Serve(method,fields,window);};
    const auto reasonOf=[&](const std::function<void()>& act)->std::string{try{act();}catch(const std::exception& error){return error.what();}return "";};
    // What a serving thread of the second window does, while this one is the first window's.
    const auto beside=[&](const std::function<void()>& act){return std::thread([act]{act();});};
    const auto token=second.HoldDrop(drag("grab-1"));keep("drop-1",token);rejects([&]{keep("drop-2",token);});
    require(first->TakePullEvents().empty()&&second.TakePullEvents().empty());  // nothing is asked before the desktop wants it
    board.sequence=8;  // something is copied on this PC meanwhile
    M closing;closing[V("owner")]=V(to);require(std::get<flutter::EncodableList>(second.Run("dropOffers",closing,window)).empty());
    M listed;std::string failed;
    auto walk=beside([&]{failed=reasonOf([&]{listed=std::get<M>(serve("manifestWalk",M{{V("offerId"),V(std::string("drop-1"))},{V("walk"),V(std::string("walk-1"))}}));});});
    const auto asked=next("manifest");
    if(asked)first->Pull("manifestDeliver",M{{V("owner"),V(from)},{V("offerId"),V(asked->offerId)},{V("items"),V(list)}});
    walk.join();require(asked&&asked->offerId=="grab-1"&&asked->relayed&&failed.empty());
    const auto& items=std::get<flutter::EncodableList>(listed.at(V("items")));
    require(items.size()==2&&std::get<int64_t>(listed.at(V("tops")))==1&&std::get<std::string>(std::get<M>(items[1]).at(V("name")))=="\xED\x8F\xB4\xEB\x8D\x94/\xEC\x95\x88.txt");
    std::vector<uint8_t> got;int64_t size=0;std::string digest;
    auto read=beside([&]{failed=reasonOf([&]{
      size=std::get<int64_t>(serve("pullOpen",M{{V("offerId"),V(std::string("drop-1"))},{V("index"),V(int64_t(0))},{V("offset"),V(int64_t(0))}}));
      got=std::get<std::vector<uint8_t>>(serve("pullRead",M{{V("length"),V(int32_t(6))}}));digest=std::get<std::string>(serve("pullDigest"));serve("pullClose");});});
    const auto wanted=next("request");
    if(wanted){
      first->Pull("pullData",M{{V("owner"),V(from)},{V("rangeId"),V(int64_t(wanted->rangeId))},{V("offset"),V(int64_t(0))},{V("bytes"),V(bytes)}});
      first->Pull("pullEnd",M{{V("owner"),V(from)},{V("rangeId"),V(int64_t(wanted->rangeId))},{V("digest"),V(sha256Of(bytes))}});
    }
    read.join();require(wanted&&wanted->offerId=="grab-1"&&wanted->relayed&&failed.empty()&&size==6&&got==bytes&&digest==sha256Of(bytes));
    require(reads==0);  // the clipboard has no part in it
    // Dropped while the drag itself still waits for its list: the first session hears that the list is another desktop's now.
    {const auto slow=drag("grab-3");std::string late;auto waits=beside([&]{late=slow->awaitList(std::chrono::milliseconds(30));});
     const auto own=next("manifest");waits.join();require(own&&own->offerId=="grab-3"&&!own->relayed&&late=="clipboard_timeout");
     const auto held=second.HoldDrop(slow);const auto told=next("manifest");require(told&&told->offerId=="grab-3"&&told->relayed);
     first->Pull("manifestDeliver",M{{V("owner"),V(from)},{V("offerId"),V(std::string("grab-3"))},{V("items"),V(list)}});
     (void)held;(void)second.HoldDrop(slow);Sleep(20);for(const auto& event:first->TakePullEvents())require(event.kind!="manifest");}
    // The first desktop's window closes before the second desktop has asked: the files are gone, and the drop says so.
    keep("drop-2",second.HoldDrop(drag("grab-2")));first.reset();
    failed=reasonOf([&]{serve("manifestWalk",M{{V("offerId"),V(std::string("drop-2"))},{V("walk"),V(std::string("walk-2"))}});});
    require(failed=="clipboard_offer_expired");
    second.Run("closeOffers",closing,window);
  }
  DestroyWindow(window);fs::remove_all(root/L"handed-first");fs::remove_all(root/L"handed-second");
}
// Through the channel as the application runs it: the capture on the clipboard thread, the paste's walk on the file-serving thread,
// which reads what the clipboard names now with a window of its own thread.
void channelServeWindow(const fs::path& root){
  const auto source=root/L"channel-source";fs::create_directories(source/L"Big");
  for(int i=0;i<260;++i)write(source/L"Big"/(L"f"+std::to_wstring(i)+L".txt"),{uint8_t('a')});
  std::mutex lock;clip::Snapshot board;board.owner=reinterpret_cast<HWND>(static_cast<uintptr_t>(0x20));board.sequence=90;board.files={source/L"Big"};
  // Each read: the reading thread, the thread of the window it read with (0: no window of this process), ReadOptions::foreignOnly.
  struct Read{DWORD caller=0,window=0;bool foreignOnly=false;};std::vector<Read> reads;
  const auto take=[&](HWND owner,bool foreignOnly){
    std::lock_guard guard(lock);DWORD pid=0;DWORD thread=owner&&IsWindow(owner)?GetWindowThreadProcessId(owner,&pid):0;if(pid!=GetCurrentProcessId())thread=0;
    reads.push_back({GetCurrentThreadId(),thread,foreignOnly});
    if(!thread)throw std::runtime_error("clipboard_owner_unavailable");
    return board;
  };
  multitap::ClientClipboardAccess access;
  access.read=[&](HWND owner,bool,bool){return take(owner,false);};
  access.readFormats=[&](HWND owner,const clip::ReadOptions& options){return take(owner,options.foreignOnly);};
  access.sequence=[&]{std::lock_guard guard(lock);return board.sequence;};access.owner=[&]{std::lock_guard guard(lock);return board.owner;};
  clip::ChangeWatchAccess quiet;quiet.add=[](HWND){return true;};quiet.remove=[](HWND){};quiet.sequence=[]{return DWORD(0);};quiet.owner=[]{return HWND(nullptr);};
  const HWND reply=messageWindow(L"QA channel replies");
  {
    multitap::ClientClipboardChannel channel(reply,quiet,[]{return false;},access,root/L"channel-state");
    const auto run=[&](const char* method,M fields){
      fields[V("owner")]=V(std::string("qa-channel"));std::optional<std::pair<bool,V>> answer;
      channel.Enqueue(flutter::MethodCall<V>(method,std::make_unique<V>(fields)),std::make_unique<flutter::MethodResultFunctions<V>>(
          [&](const V* value){answer.emplace(true,value?*value:V());},
          [&](const std::string& code,const std::string&,const V*){answer.emplace(false,V(code));},
          [&]{answer.emplace(false,V(std::string("not_implemented")));}));
      for(int i=0;i<2000&&!answer;++i){channel.Complete();if(!answer)Sleep(5);}
      require(answer.has_value());return *answer;
    };
    const auto captured=run("capture",M{{V("formats"),V(true)},{V("pull"),V(true)},{V("onPaste"),V(true)},{V("deferred"),V(true)},{V("offerId"),V(std::string("qa-channel-copy"))}});
    require(captured.first&&std::get<bool>(std::get<M>(captured.second).at(V("deferred"))));
    require(run("release",M{}).first);
    size_t before=0;{std::lock_guard guard(lock);require(!reads.empty());++board.sequence;before=reads.size();}  // renumbered, the same paths
    const auto walked=run("manifestWalk",M{{V("offerId"),V(std::string("qa-channel-copy"))},{V("walk"),V(std::string("qa-channel-walk"))}});
    require(walked.first&&std::get<flutter::EncodableList>(std::get<M>(walked.second).at(V("items"))).size()==261);
    std::lock_guard guard(lock);require(reads.size()==before+1);
    const auto& capture=reads.front();const auto& serving=reads.back();
    require(serving.window==serving.caller&&serving.caller!=capture.caller&&serving.foreignOnly);
  }
  DestroyWindow(reply);fs::remove_all(root/L"channel-state");fs::remove_all(source);
}
void pumpFor(std::chrono::milliseconds span){
  const auto end=std::chrono::steady_clock::now()+span;MSG message{};
  while(std::chrono::steady_clock::now()<end){
    while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)){TranslateMessage(&message);DispatchMessageW(&message);}
    MsgWaitForMultipleObjects(0,nullptr,FALSE,10,QS_ALLINPUT);
  }
}
// A slow virtual copy (a zip folder, a phone, mail attachments): about 3 s for 4 MiB in 64 KiB reads.
vsrc::Source* slowVirtualCopy(bool declared=true){vsrc::Item item;item.name=L"big.bin";item.data.assign(4*1024*1024,7);item.slowMs=50;item.declareSize=declared;return new vsrc::Source({item});}
// The staged copy a stop dropped is deleted once its current source read returns: no "source-" folder is left in the parent.
bool stageDropped(const fs::path& parent,const std::function<void()>& wait=[]{Sleep(10);}){
  for(int i=0;i<300;++i){
    bool left=false;std::error_code error;
    if(fs::exists(parent,error))for(const auto& entry:fs::directory_iterator(parent,error))if(entry.path().filename().wstring().rfind(L"source-",0)==0)left=true;
    if(!left)return true;wait();
  }
  return false;
}
// Staging virtual files ends when its caller says stop (VirtualStageOptions::stop), not only when the source finishes or stalls for a
// minute, and the copy is dropped.
void stagingStops(const fs::path& root){
  auto* source=slowVirtualCopy();
  clip::VirtualStageOptions options;options.parent=root/L"stage-stop";options.bounds=clip::Bounds::scale();
  std::atomic<bool> stop{false};options.stop=[&]{return stop.load();};
  std::thread later([&]{Sleep(300);stop=true;});
  const auto start=std::chrono::steady_clock::now();std::string failure;
  try{clip::stageVirtualFiles(source,options);}catch(const std::exception& error){failure=error.what();}
  const auto took=std::chrono::steady_clock::now()-start;later.join();
  require(failure=="clipboard_cancelled"&&took<std::chrono::milliseconds(1000));
  require(stageDropped(options.parent));source->Release();fs::remove_all(options.parent);
}
// One virtual file of `size` bytes; `slowMs` per 64 KiB read.
vsrc::Item virtualItem(const wchar_t* name,size_t size,bool declared=true,int slowMs=0){vsrc::Item item;item.name=name;item.data.assign(size,uint8_t(size%251));item.declareSize=declared;item.slowMs=slowMs;return item;}
// At copy time a pair that can ask for the list later reads only a small, quick virtual copy (VirtualStageOptions::eager); anything else
// ends as VirtualCopyLater: without reading a byte when the descriptors already say so, otherwise as soon as a bound is passed.
void virtualCopyLater(const fs::path& root){
  clip::VirtualStageOptions options;options.parent=root/L"stage-eager";options.bounds=clip::Bounds::scale();
  // (the times are this test's: long enough for a loaded PC where a copy has to be read, short where it must not be)
  const auto within=[&](int time,int smallTime){options.eager=clip::VirtualStageOptions::Eager{clip::eagerManifestEntries,clip::eagerManifestBytes,std::chrono::milliseconds(time),std::chrono::milliseconds(smallTime)};};
  within(20000,20000);
  const auto later=[&](std::vector<vsrc::Item> items,int& contents){
    auto* source=new vsrc::Source(std::move(items));bool put=false;
    try{const auto staged=clip::stageVirtualFiles(source,options);require(staged!=nullptr);}catch(const clip::VirtualCopyLater&){put=true;}
    contents=source->contentCalls;source->Release();return put;
  };
  int contents=0;
  require(!later({virtualItem(L"a.txt",300),virtualItem(L"b.bin",200000,false)},contents)&&contents==2);
  std::vector<vsrc::Item> many;for(int i=0;i<300;++i)many.push_back(virtualItem((L"f"+std::to_wstring(i)).c_str(),10));
  require(later(many,contents)&&contents==0);
  require(later({virtualItem(L"big.zip",17*1024*1024)},contents)&&contents==0);
  require(later({virtualItem(L"unknown.bin",17*1024*1024,false)},contents)&&contents==1);  // no size declared: met while reading
  // Slow: a copy that does not say its size gets the short time, one known to be small the longer one (a program that takes nothing but
  // file paths can be given only a copy read now).
  within(400,20000);
  auto start=std::chrono::steady_clock::now();const auto took=[&]{return std::chrono::steady_clock::now()-start;};
  require(later({virtualItem(L"slow.bin",4*1024*1024,false,50)},contents)&&took()>=std::chrono::milliseconds(400)&&took()<std::chrono::milliseconds(2500));
  start=std::chrono::steady_clock::now();
  require(!later({virtualItem(L"photo.jpg",1024*1024,true,50)},contents)&&took()>std::chrono::milliseconds(700));
  require(later({virtualItem(L"photo.jpg",1024*1024,true,50),virtualItem(L"note.txt",10,false)},contents));
  within(400,600);start=std::chrono::steady_clock::now();
  require(later({virtualItem(L"slow.bin",4*1024*1024,true,50)},contents)&&took()>=std::chrono::milliseconds(600)&&took()<std::chrono::milliseconds(2500));
  require(stageDropped(options.parent));fs::remove_all(options.parent);
}
// The paste of such a copy (clip::stageDeferred): its files are read into a private folder, with what was read reported on the way, listed,
// and kept as long as the offer; what the caller throws on the way ends it and comes out; a copy replaced meanwhile is refused.
void virtualCopyReadOnPaste(const fs::path& root){
  const fs::path parent=root/L"stage-paste";
  clip::OfferRegistry registry;registry.addVirtual("qa-virtual",7);
  const auto copy=registry.deferred("qa-virtual");
  require(copy&&copy->virtualFiles()&&copy->sequence==7&&!copy->listed&&registry.listing("qa-virtual"));
  registry.addDeferred("qa-paths",{root/L"somewhere"},8);require(!registry.deferred("qa-paths")->virtualFiles());
  // A session that ends takes its own copies along and leaves another session's.
  clip::OfferRegistry two;two.addVirtual("qa-first",1,"one");two.addDeferred("qa-second",{root/L"somewhere"},2,"two");
  two.clear("one");require(!two.deferred("qa-first")&&two.deferred("qa-second")&&two.size()==1);two.clear();require(two.size()==0);
  vsrc::Item folder;folder.name=L"Archive\\";folder.directory=true;
  auto* source=new vsrc::Source({folder,virtualItem(L"Archive\\one.bin",3*1024*1024,false,10),virtualItem(L"Archive\\sub/two.bin",700)});
  const auto stage=[&](const clip::VirtualStageOptions& options){require(options.expectedSequence==DWORD(7)&&!options.eager&&options.parent==parent);return clip::stageVirtualFiles(source,options);};
  std::vector<uint64_t> read;size_t most=0;
  auto offer=clip::stageDeferred("qa-virtual",*copy,parent,clip::Bounds::scale(),[&](size_t items,uint64_t bytes){read.push_back(bytes);most=(std::max)(most,items);},stage);
  require(offer->id()=="qa-virtual"&&offer->items().size()==4&&offer->tops()==1&&offer->totalBytes()==3*1024*1024+700);
  require(std::is_sorted(read.begin(),read.end())&&read.size()>=3&&read.back()==3*1024*1024+700&&most>=3);
  require(std::any_of(read.begin(),read.end(),[&](uint64_t bytes){return bytes>0&&bytes<read.back();}));
  require(registry.materialize("qa-virtual",offer)&&registry.find("qa-virtual")==offer);
  auto reader=offer->open(0,0);size_t got=0;for(;;){const auto part=reader->next(65536);if(part.empty())break;got+=part.size();}
  require(got==offer->fileSize(0)&&reader->digest().size()==64);reader.reset();
  registry.remove("qa-virtual");offer.reset();require(stageDropped(parent));  // the folder goes with the offer
  // The peer's cancel (or a policy that changed) in the middle.
  std::string reason;const auto start=std::chrono::steady_clock::now();auto* slow=slowVirtualCopy();
  try{clip::stageDeferred("qa-virtual",*copy,parent,clip::Bounds::scale(),[&](size_t,uint64_t bytes){if(bytes)throw std::runtime_error("clipboard_policy_denied");},[&](const clip::VirtualStageOptions& options){return clip::stageVirtualFiles(slow,options);});}
  catch(const std::exception& error){reason=error.what();}
  require(reason=="clipboard_policy_denied"&&std::chrono::steady_clock::now()-start<std::chrono::milliseconds(1000)&&stageDropped(parent));
  slow->Release();source->Release();fs::remove_all(parent);
}
// Through the channel: a large virtual copy is announced within the copy-time bound and read when the desktop pastes it, on a thread of
// its own (the files of another copy are served meanwhile), with progress; the peer's cancel and the window closing end the reading.
void channelVirtualCopy(const fs::path& root){
  auto* source=slowVirtualCopy(false);write(root/L"other.bin",{1,2,3,4});const auto parent=root/L"virtual-channel";
  std::atomic<bool> files{true};std::atomic<DWORD> sequence{7};std::atomic<int> stages{0};
  multitap::ClientClipboardAccess access;
  access.readFormats=[&](HWND,const clip::ReadOptions& options){
    clip::Snapshot board;board.sequence=sequence;board.owner=reinterpret_cast<HWND>(static_cast<uintptr_t>(0x20));
    if(files){board.files={root/L"other.bin"};return board;}
    if(!options.virtualFiles)throw std::runtime_error("unsupported_clipboard_format");
    require(options.virtualFiles->eager.has_value());
    try{clip::stageVirtualFiles(source,*options.virtualFiles);}catch(const clip::VirtualCopyLater&){board.virtualLater=true;}
    return board;
  };
  access.read=[](HWND,bool,bool)->clip::Snapshot{throw std::runtime_error("unsupported_clipboard_format");};
  access.stageVirtual=[&](const clip::VirtualStageOptions& options){require(options.expectedSequence==DWORD(7)&&options.parent==parent);++stages;return clip::stageVirtualFiles(source,options);};
  access.sequence=[&]{return sequence.load();};access.owner=[]{return HWND(nullptr);};
  clip::ChangeWatchAccess quiet;quiet.add=[](HWND){return true;};quiet.remove=[](HWND){};quiet.sequence=[]{return DWORD(0);};quiet.owner=[]{return HWND(nullptr);};
  const HWND reply=messageWindow(L"QA virtual replies");
  auto channel=std::make_unique<multitap::ClientClipboardChannel>(reply,quiet,[]{return false;},access,parent);
  std::vector<multitap::PullEvent> events;channel->SetPullHandler([&](const multitap::PullEvent& event){events.push_back(event);});
  struct Answer{bool done=false,ok=false;std::string code;V value;};
  const auto send=[&](const char* method,M fields,Answer& answer,const char* session="qa-virtual"){
    fields[V("owner")]=V(std::string(session));
    channel->Enqueue(flutter::MethodCall<V>(method,std::make_unique<V>(fields)),std::make_unique<flutter::MethodResultFunctions<V>>(
        [&answer](const V* value){answer.done=true;answer.ok=true;if(value)answer.value=*value;},
        [&answer](const std::string& code,const std::string&,const V*){answer.done=true;answer.code=code;},
        [&answer]{answer.done=true;answer.code="not_implemented";}));
  };
  const auto settle=[&](Answer& answer,std::chrono::milliseconds limit){
    const auto end=std::chrono::steady_clock::now()+limit;
    while(!answer.done&&std::chrono::steady_clock::now()<end){channel->DeliverPullEvents();channel->Complete();if(!answer.done)Sleep(5);}
    return answer.done;
  };
  const auto capture=[&](const char* id){return M{{V("formats"),V(true)},{V("pull"),V(true)},{V("onPaste"),V(true)},{V("deferred"),V(true)},{V("offerId"),V(std::string(id))}};};
  const auto walk=[&](const char* id,const char* name){return M{{V("offerId"),V(std::string(id))},{V("walk"),V(std::string(name))}};};
  Answer plain,zipped;
  send("capture",capture("qa-files"),plain);require(settle(plain,std::chrono::milliseconds(2000))&&plain.ok&&std::get<M>(plain.value).count(V("deferred"))==0);
  files=false;const auto copied=std::chrono::steady_clock::now();
  send("capture",capture("qa-zip"),zipped);require(settle(zipped,std::chrono::milliseconds(3000))&&zipped.ok);
  require(std::chrono::steady_clock::now()-copied<clip::eagerVirtualTime+std::chrono::milliseconds(1500)&&stages==0);
  {const auto& made=std::get<M>(zipped.value);require(std::get<bool>(made.at(V("deferred")))&&std::get<bool>(made.at(V("offer")))&&std::get<flutter::EncodableList>(made.at(V("items"))).empty());}
  // The paste reads the copy; a file of the other copy is served while it does.
  Answer pasted,opened,part,closed;
  send("manifestWalk",walk("qa-zip","w1"),pasted);for(int i=0;i<200&&stages==0;++i)Sleep(5);require(stages==1);
  send("pullOpen",M{{V("offerId"),V(std::string("qa-files"))},{V("index"),V(int64_t(0))},{V("offset"),V(int64_t(0))}},opened);require(settle(opened,std::chrono::milliseconds(2000))&&opened.ok);
  send("pullRead",M{{V("length"),V(int64_t(4))}},part);require(settle(part,std::chrono::milliseconds(2000))&&part.ok&&std::get<std::vector<uint8_t>>(part.value).size()==4);
  send("pullClose",M{},closed);require(settle(closed,std::chrono::milliseconds(2000))&&closed.ok&&!pasted.done);
  // Another session ends meanwhile: this one's paste goes on.
  Answer ended;send("closeOffers",M{},ended,"qa-earlier");require(settle(ended,std::chrono::milliseconds(2000))&&ended.ok&&!pasted.done);
  require(settle(pasted,std::chrono::milliseconds(15000))&&pasted.ok);
  {const auto& list=std::get<flutter::EncodableList>(std::get<M>(pasted.value).at(V("items")));require(list.size()==1&&std::get<int64_t>(std::get<M>(list[0]).at(V("size")))==4*1024*1024);}
  require(std::count_if(events.begin(),events.end(),[](const auto& event){return event.kind=="manifestProgress"&&event.offerId=="qa-zip"&&event.offset>0;})>=1);
  // Pasted again: the copy read before serves.
  Answer again;send("manifestWalk",walk("qa-zip","w2"),again);require(settle(again,std::chrono::milliseconds(2000))&&again.ok&&stages==1);
  // Another such copy; the desktop gives up, then asks again after something else was copied on the PC.
  Answer next,stopped,cancelled,gone;
  send("capture",capture("qa-mail"),next);require(settle(next,std::chrono::milliseconds(3000))&&next.ok);
  send("manifestWalk",walk("qa-mail","w3"),stopped);for(int i=0;i<200&&stages==1;++i)Sleep(5);require(stages==2);
  send("manifestCancel",M{{V("walk"),V(std::string("w3"))}},cancelled);require(cancelled.ok&&settle(stopped,std::chrono::milliseconds(1000))&&stopped.code=="clipboard_cancelled");
  Answer closing;send("manifestWalk",walk("qa-mail","w4"),closing);for(int i=0;i<200&&stages==2;++i)Sleep(5);require(stages==3);
  const auto leaving=std::chrono::steady_clock::now();channel.reset();
  require(std::chrono::steady_clock::now()-leaving<std::chrono::milliseconds(1000)&&closing.done&&closing.code=="clipboard_cancelled");
  // A copy replaced before its paste is no longer the copy.
  channel=std::make_unique<multitap::ClientClipboardChannel>(reply,quiet,[]{return false;},access,parent);
  Answer last;send("capture",capture("qa-gone"),last);require(settle(last,std::chrono::milliseconds(3000))&&last.ok);
  sequence=8;send("manifestWalk",walk("qa-gone","w5"),gone);require(settle(gone,std::chrono::milliseconds(1000))&&gone.code=="clipboard_offer_expired"&&stages==3);
  channel.reset();DestroyWindow(reply);require(stageDropped(parent));source->Release();fs::remove_all(parent);fs::remove(root/L"other.bin");
}
// A file asked for waits as long as the offering side is heard at work on another copy's list (PullOffer::laneAlive), and no longer.
void pullWaitsBehindAList(){
  for(const bool busy:{true,false}){
    clip::PullHooks hooks;std::atomic<uint64_t> asked{0};hooks.request=[&](uint64_t range,const std::string&,size_t,uint64_t){asked=range;};
    hooks.cancel=[](uint64_t){};hooks.failed=[](uint64_t,size_t,const std::string&){};hooks.ackChunk=[](uint64_t,size_t,uint64_t){};
    clip::PullTimeouts timeouts;timeouts.idle=std::chrono::milliseconds(1000);
    const std::vector<uint8_t> text{'a','b','c'};clip::Item item;item.kind="text";item.size=text.size();
    auto offer=clip::PullOffer::createContent(busy?"qa-lane-busy":"qa-lane-quiet","text",{item},hooks,timeouts);
    IDataObject* data=offer->dataObject();HRESULT result=E_FAIL;std::atomic<bool> done{false};
    std::thread paste([&]{FORMATETC wanted{CF_UNICODETEXT,nullptr,DVASPECT_CONTENT,-1,TYMED_HGLOBAL};STGMEDIUM medium{};result=data->GetData(&wanted,&medium);if(SUCCEEDED(result))ReleaseStgMedium(&medium);done=true;});
    for(int i=0;i<400&&!asked;++i)Sleep(5);require(asked!=0);
    for(int i=0;i<22;++i){Sleep(100);if(busy)offer->laneAlive();}
    require(done!=busy);
    if(busy){offer->deliver(asked,0,text);offer->finish(asked,"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");}
    paste.join();require(SUCCEEDED(result)==busy);offer->shutdown("clipboard_transport_closed");data->Release();
  }
}
// The window closing ends a capture that stages virtual files: the channel's destructor (the platform thread every window shares)
// does not wait for the copy.
void channelCloseStopsStaging(const fs::path& root){
  auto* source=slowVirtualCopy();std::atomic<bool> staging{false};
  multitap::ClientClipboardAccess access;
  // The PC clipboard holds virtual files: the read stages them with the options the capture passes, as clipboard::read does.
  access.readFormats=[&](HWND,const clip::ReadOptions& options){
    require(options.virtualFiles.has_value());staging=true;
    clip::Snapshot board;board.sequence=7;board.owner=reinterpret_cast<HWND>(static_cast<uintptr_t>(0x20));
    board.staged=clip::stageVirtualFiles(source,*options.virtualFiles);board.files=board.staged->tops;return board;
  };
  access.read=[](HWND,bool,bool)->clip::Snapshot{throw std::runtime_error("unsupported_clipboard_format");};
  access.sequence=[]{return DWORD(7);};access.owner=[]{return HWND(nullptr);};
  clip::ChangeWatchAccess quiet;quiet.add=[](HWND){return true;};quiet.remove=[](HWND){};quiet.sequence=[]{return DWORD(0);};quiet.owner=[]{return HWND(nullptr);};
  const HWND reply=messageWindow(L"QA staging replies");
  auto channel=std::make_unique<multitap::ClientClipboardChannel>(reply,quiet,[]{return false;},access,root/L"stage-channel");
  bool answered=false;std::string code;
  channel->Enqueue(flutter::MethodCall<V>("capture",std::make_unique<V>(M{{V("owner"),V(std::string("qa-stage"))},{V("formats"),V(true)}})),
      std::make_unique<flutter::MethodResultFunctions<V>>([&](const V*){answered=true;},[&](const std::string& failure,const std::string&,const V*){answered=true;code=failure;},[&]{answered=true;}));
  for(int i=0;i<400&&!staging;++i)Sleep(5);
  require(staging);Sleep(300);  // the copy is under way
  const auto start=std::chrono::steady_clock::now();channel.reset();const auto closing=std::chrono::steady_clock::now()-start;
  require(closing<std::chrono::milliseconds(1000)&&answered&&code=="clipboard_cancelled");
  DestroyWindow(reply);require(stageDropped(root/L"stage-channel"));source->Release();fs::remove_all(root/L"stage-channel");
}
// The window closing does not wait for a read of the PC's files that does not return by itself (a share that stopped answering, a
// cloud file still being fetched): the channel's destructor, on the platform thread every window shares, cancels the read and
// returns. Two such reads, each with a channel of its own. One is the open of a file the desktop pastes, on the serve thread: here it
// waits for another handle's exclusive oplock as it would for a share, and the clipboard thread waits for the serve thread on its way
// out. The other is a read inside the walk of a copy that is read at paste, on the walk's thread (an empty pipe stands for the file).
void channelCloseOverAStalledRead(const fs::path& root){
  const auto parent=root/L"stalled-channel";write(root/L"stalled.bin",{1,2,3,4});
  for(const bool walk:{false,true}){
    auto* source=slowVirtualCopy(false);
    HANDLE pipeRead=nullptr,pipeWrite=nullptr;require(CreatePipe(&pipeRead,&pipeWrite,nullptr,0));
    std::atomic<bool> reading{false};std::atomic<DWORD> readEnded{ERROR_SUCCESS};
    multitap::ClientClipboardAccess access;
    access.readFormats=[&](HWND,const clip::ReadOptions& options){
      clip::Snapshot board;board.sequence=7;board.owner=reinterpret_cast<HWND>(static_cast<uintptr_t>(0x20));
      if(!walk){board.files={root/L"stalled.bin"};return board;}
      if(!options.virtualFiles)throw std::runtime_error("unsupported_clipboard_format");
      try{clip::stageVirtualFiles(source,*options.virtualFiles);}catch(const clip::VirtualCopyLater&){board.virtualLater=true;}
      return board;
    };
    access.read=[](HWND,bool,bool)->clip::Snapshot{throw std::runtime_error("unsupported_clipboard_format");};
    access.stageVirtual=[&](const clip::VirtualStageOptions&)->std::shared_ptr<clip::StagedSource>{
      char byte=0;DWORD got=0;reading=true;
      readEnded=ReadFile(pipeRead,&byte,1,&got,nullptr)?DWORD(ERROR_SUCCESS):GetLastError();
      throw std::runtime_error("clipboard_selected_file_unavailable");
    };
    access.sequence=[]{return DWORD(7);};access.owner=[]{return HWND(nullptr);};
    clip::ChangeWatchAccess quiet;quiet.add=[](HWND){return true;};quiet.remove=[](HWND){};quiet.sequence=[]{return DWORD(0);};quiet.owner=[]{return HWND(nullptr);};
    const HWND reply=messageWindow(L"QA stalled replies");
    auto channel=std::make_unique<multitap::ClientClipboardChannel>(reply,quiet,[]{return false;},access,parent);
    struct Answer{bool done=false,ok=false;std::string code;};
    const auto send=[&](const char* method,M fields,Answer& answer){
      fields[V("owner")]=V(std::string("qa-stalled"));
      channel->Enqueue(flutter::MethodCall<V>(method,std::make_unique<V>(fields)),std::make_unique<flutter::MethodResultFunctions<V>>(
          [&answer](const V*){answer.done=true;answer.ok=true;},
          [&answer](const std::string& code,const std::string&,const V*){answer.done=true;answer.code=code;},
          [&answer]{answer.done=true;answer.code="not_implemented";}));
    };
    const auto settle=[&](Answer& answer,std::chrono::milliseconds limit){
      const auto end=std::chrono::steady_clock::now()+limit;
      while(!answer.done&&std::chrono::steady_clock::now()<end){channel->DeliverPullEvents();channel->Complete();if(!answer.done)Sleep(5);}
      return answer.done;
    };
    Answer copied,stalled;
    send("capture",M{{V("formats"),V(true)},{V("pull"),V(true)},{V("onPaste"),V(true)},{V("deferred"),V(true)},{V("offerId"),V(std::string("qa-stalled-copy"))}},copied);
    require(settle(copied,std::chrono::milliseconds(3000))&&copied.ok);
    HANDLE held=INVALID_HANDLE_VALUE;OVERLAPPED broken{};broken.hEvent=CreateEventW(nullptr,TRUE,FALSE,nullptr);require(broken.hEvent!=nullptr);
    if(walk){
      send("manifestWalk",M{{V("offerId"),V(std::string("qa-stalled-copy"))},{V("walk"),V(std::string("w1"))}},stalled);
      for(int i=0;i<400&&!reading;++i)Sleep(5);
      require(reading);
    }else{
      // The exclusive oplock: the next open of the file for its data waits until this handle answers or closes. It is granted once
      // nothing else has the file open (a scanner may, just after the file was made).
      for(int i=0;i<60&&held==INVALID_HANDLE_VALUE;++i){
        held=CreateFileW((root/L"stalled.bin").c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_FLAG_OVERLAPPED,nullptr);
        require(held!=INVALID_HANDLE_VALUE);
        if(DeviceIoControl(held,FSCTL_REQUEST_OPLOCK_LEVEL_1,nullptr,0,nullptr,0,nullptr,&broken)||GetLastError()!=ERROR_IO_PENDING){CloseHandle(held);held=INVALID_HANDLE_VALUE;Sleep(50);}
      }
      require(held!=INVALID_HANDLE_VALUE);
      send("pullOpen",M{{V("offerId"),V(std::string("qa-stalled-copy"))},{V("index"),V(int64_t(0))},{V("offset"),V(int64_t(0))}},stalled);
      require(WaitForSingleObject(broken.hEvent,5000)==WAIT_OBJECT_0);  // an open has reached the oplock
    }
    require(!settle(stalled,std::chrono::milliseconds(400)));  // the read does not return
    // What the read waits for ends six seconds from here: a build that waits for the read fails the bound below and does not hang.
    std::atomic<bool> left{false};
    std::thread rescue([&]{for(int i=0;i<60&&!left;++i)Sleep(100);if(held!=INVALID_HANDLE_VALUE)CloseHandle(held);const char byte=1;DWORD put=0;WriteFile(pipeWrite,&byte,1,&put,nullptr);});
    const auto leaving=std::chrono::steady_clock::now();channel.reset();const auto took=std::chrono::steady_clock::now()-leaving;
    left=true;rescue.join();
    if(!walk)require(took<std::chrono::milliseconds(1500));  // the open on the serve thread was cancelled
    else require(took<std::chrono::milliseconds(1500)&&readEnded==DWORD(ERROR_OPERATION_ABORTED));  // the read on the walk's thread was
    require(stalled.done&&!stalled.ok);
    CloseHandle(pipeRead);CloseHandle(pipeWrite);CloseHandle(broken.hEvent);DestroyWindow(reply);source->Release();fs::remove_all(parent);
  }
  fs::remove(root/L"stalled.bin");
}
// The window thread can handle the notification of a write of the clipboard thread before that write has said its number (the files
// of the peer's offer, published as a data object, were taken for a copy made on the PC). What a window of the clipboard thread owns
// is this client's own all the same: not announced, and found as own. Another program's copy and an ownerless clipboard are announced.
void channelOwnWriteBeforeItsNumber(const fs::path& root){
  write(root/L"own.bin",{1});
  std::atomic<DWORD> sequence{7};std::atomic<HWND> owner{nullptr},writer{nullptr},other{nullptr};
  multitap::ClientClipboardAccess access;
  // Runs on the clipboard thread: its own window, and another window of that thread (as the OLE window of a data object is).
  access.readFormats=[&](HWND window,const clip::ReadOptions&){
    writer=window;if(!other.load())other=CreateWindowExW(0,L"STATIC",L"QA window of the clipboard thread",0,0,0,0,0,HWND_MESSAGE,nullptr,GetModuleHandleW(nullptr),nullptr);
    clip::Snapshot board;board.sequence=sequence;board.owner=reinterpret_cast<HWND>(static_cast<uintptr_t>(0x20));board.files={root/L"own.bin"};return board;
  };
  access.read=[](HWND,bool,bool)->clip::Snapshot{throw std::runtime_error("unsupported_clipboard_format");};
  access.sequence=[&]{return sequence.load();};access.owner=[]{return HWND(nullptr);};
  clip::ChangeWatchAccess seen;seen.add=[](HWND){return true;};seen.remove=[](HWND){};seen.sequence=[&]{return sequence.load();};seen.owner=[&]{return owner.load();};
  const HWND reply=messageWindow(L"QA own write replies");
  auto channel=std::make_unique<multitap::ClientClipboardChannel>(reply,seen,[]{return true;},access,root/L"own-channel");
  std::vector<DWORD> announced;channel->SetChanged([&](const std::string&,DWORD changed){announced.push_back(changed);});
  bool answered=false;
  channel->Enqueue(flutter::MethodCall<V>("capture",std::make_unique<V>(M{{V("owner"),V(std::string("qa-own"))},{V("formats"),V(true)}})),
      std::make_unique<flutter::MethodResultFunctions<V>>([&](const V*){answered=true;},[&](const std::string&,const std::string&,const V*){answered=true;},[&]{answered=true;}));
  for(int i=0;i<600&&!answered;++i){channel->Complete();if(!answered)Sleep(5);}
  require(answered&&writer.load()&&other.load()&&other.load()!=writer.load());
  DWORD process=0;require(GetWindowThreadProcessId(other.load(),&process)==GetWindowThreadProcessId(writer.load(),nullptr)&&GetWindowThreadProcessId(other.load(),nullptr)!=GetCurrentThreadId());
  require(channel->Watch("qa-own",true)==7);
  // Another program's copy (here: a window of this thread, which is not the clipboard thread).
  sequence=8;owner=reply;channel->ClipboardChanged();require(announced==std::vector<DWORD>{8}&&!channel->WatchFoundOwn());
  // The clipboard thread's data object, its number not said yet.
  sequence=9;owner=other.load();channel->ClipboardChanged();require(announced==std::vector<DWORD>{8}&&channel->WatchFoundOwn());
  // Nobody owns the clipboard (a program emptied it and left).
  sequence=10;owner=nullptr;channel->ClipboardChanged();require((announced==std::vector<DWORD>{8,10})&&!channel->WatchFoundOwn());
  channel.reset();DestroyWindow(reply);fs::remove_all(root/L"own-channel");fs::remove(root/L"own.bin");
}
// Its session stops a capture (stopCapture, answered at once on the platform thread): the one staging virtual files ends within a
// second and its copy is deleted, one still queued reads nothing, another session's stop touches none of them (nor its queued
// capture), and a capture asked for after a stop runs as usual.
void channelStopCapture(const fs::path& root){
  auto* source=slowVirtualCopy();std::atomic<int> reads{0};std::atomic<bool> staging{false};
  write(root/L"stop-after.txt",{uint8_t('a')});
  multitap::ClientClipboardAccess access;
  // The first read finds a slow virtual copy (a zip folder), staged with the options the capture passes, as clipboard::read does;
  // any later read finds one small file.
  access.readFormats=[&](HWND,const clip::ReadOptions& options){
    clip::Snapshot board;board.sequence=7;board.owner=reinterpret_cast<HWND>(static_cast<uintptr_t>(0x20));
    if(reads++==0){require(options.virtualFiles.has_value());staging=true;board.staged=clip::stageVirtualFiles(source,*options.virtualFiles);board.files=board.staged->tops;}
    else board.files={root/L"stop-after.txt"};
    return board;
  };
  access.read=[](HWND,bool,bool)->clip::Snapshot{throw std::runtime_error("unsupported_clipboard_format");};
  access.sequence=[]{return DWORD(7);};access.owner=[]{return HWND(nullptr);};
  clip::ChangeWatchAccess quiet;quiet.add=[](HWND){return true;};quiet.remove=[](HWND){};quiet.sequence=[]{return DWORD(0);};quiet.owner=[]{return HWND(nullptr);};
  const HWND reply=messageWindow(L"QA stop replies");
  {
    multitap::ClientClipboardChannel channel(reply,quiet,[]{return false;},access,root/L"stop-channel");
    struct Answer{bool done=false,ok=false;std::string code;};
    const auto send=[&](const char* method,const std::string& owner,M fields,Answer& answer){
      fields[V("owner")]=V(owner);
      channel.Enqueue(flutter::MethodCall<V>(method,std::make_unique<V>(fields)),std::make_unique<flutter::MethodResultFunctions<V>>(
          [&answer](const V*){answer.done=true;answer.ok=true;},
          [&answer](const std::string& code,const std::string&,const V*){answer.done=true;answer.code=code;},
          [&answer]{answer.done=true;answer.code="not_implemented";}));
    };
    const auto settle=[&](Answer& answer,std::chrono::milliseconds limit){
      const auto end=std::chrono::steady_clock::now()+limit;
      while(!answer.done&&std::chrono::steady_clock::now()<end){channel.Complete();if(!answer.done)Sleep(5);}
      return answer.done;
    };
    const M capture{{V("formats"),V(true)}};
    Answer busy,queued,kept,other,stopQueued,stopBusy;
    send("capture","qa-busy",capture,busy);
    for(int i=0;i<400&&!staging;++i)Sleep(5);
    require(staging);
    send("capture","qa-stop",capture,queued);  // waits behind the copy under way
    send("capture","qa-keep",capture,kept);  // and so does this one, which nobody stops
    send("stopCapture","qa-other",M{},other);require(other.done&&other.ok);
    require(!settle(busy,std::chrono::milliseconds(300)));  // another session's stop: the copy goes on
    send("stopCapture","qa-stop",M{},stopQueued);require(stopQueued.done&&stopQueued.ok);
    require(!settle(busy,std::chrono::milliseconds(300)));  // the queued capture's stop: the copy under way goes on
    send("stopCapture","qa-busy",M{},stopBusy);require(stopBusy.done&&stopBusy.ok);
    require(settle(busy,std::chrono::milliseconds(1000))&&busy.code=="clipboard_cancelled");
    require(settle(queued,std::chrono::milliseconds(1000))&&queued.code=="clipboard_cancelled");
    require(settle(kept,std::chrono::milliseconds(2000))&&kept.ok&&reads==2);
    require(stageDropped(root/L"stop-channel"));
    Answer released;send("release","qa-keep",M{},released);require(settle(released,std::chrono::milliseconds(2000))&&released.ok);
    // A capture asked for after its stop runs as usual, and so does one after a stop that came when nothing ran.
    Answer later,late,after;
    send("capture","qa-stop",capture,later);require(settle(later,std::chrono::milliseconds(2000))&&later.ok&&reads==3);
    send("stopCapture","qa-stop",M{},late);require(late.done&&late.ok);
    send("capture","qa-stop",capture,after);require(settle(after,std::chrono::milliseconds(2000))&&after.ok&&reads==4);
    // A stop names one session and nothing else.
    Answer unnamed,extra;
    send("stopCapture","",M{},unnamed);require(unnamed.done&&!unnamed.ok);
    send("stopCapture","qa-stop",M{{V("formats"),V(true)}},extra);require(extra.done&&!extra.ok);
  }
  DestroyWindow(reply);source->Release();fs::remove_all(root/L"stop-channel");fs::remove(root/L"stop-after.txt");
}
// A memory clipboard for PendingClipboard (no window hook, no real clipboard): what a paste gets lands in `formats`.
struct PendingBoard {
  struct Medium final:multitap::PendingClipboardMedium{std::vector<uint8_t> bytes;explicit Medium(std::vector<uint8_t> value):bytes(std::move(value)){}};
  std::mutex mutex;DWORD sequence=100;HWND owner=reinterpret_cast<HWND>(static_cast<uintptr_t>(2));const HWND mine=reinterpret_cast<HWND>(static_cast<uintptr_t>(1));
  std::map<UINT,std::vector<uint8_t>> formats;int tokens=0;
  std::vector<uint8_t> published(UINT format){std::lock_guard lock(mutex);const auto found=formats.find(format);return found==formats.end()?std::vector<uint8_t>{}:found->second;}
  multitap::PendingClipboardAccess access(){
    multitap::PendingClipboardAccess a;a.installWindowHook=false;
    a.sequence=[this]{std::lock_guard lock(mutex);return sequence;};a.owner=[this]{std::lock_guard lock(mutex);return owner;};
    a.open=[](HWND){return true;};a.close=[]{};a.count=[this]{std::lock_guard lock(mutex);return int(formats.size());};
    a.empty=[this]{std::lock_guard lock(mutex);++sequence;owner=mine;formats.clear();return true;};
    a.pngFormat=[]{return UINT(0xc001);};a.htmlFormat=[]{return UINT(0xc002);};
    a.delayed=[this](UINT format){std::lock_guard lock(mutex);formats[format]={};return true;};
    a.prepare=[](std::vector<uint8_t> bytes)->multitap::PendingClipboardMediumPtr{return std::make_shared<Medium>(std::move(bytes));};
    a.publish=[this](UINT format,const multitap::PendingClipboardMediumPtr& value){const auto medium=std::dynamic_pointer_cast<Medium>(value);if(!medium)return false;std::lock_guard lock(mutex);++sequence;formats[format]=medium->bytes;return true;};
    a.adopt=[](HGLOBAL memory)->multitap::PendingClipboardMediumPtr{const size_t size=GlobalSize(memory);const auto* raw=static_cast<const uint8_t*>(GlobalLock(memory));require(raw!=nullptr);std::vector<uint8_t> bytes(raw,raw+size);GlobalUnlock(memory);GlobalFree(memory);return std::make_shared<Medium>(std::move(bytes));};
    a.decodeImage=[](const std::vector<uint8_t>&,uint32_t width,uint32_t height){return std::vector<uint8_t>(size_t(width)*height*4,128);};
    a.token=[this]{std::lock_guard lock(mutex);return "qa-pending-"+std::to_string(++tokens);};
    return a;
  }
};
// The delivery worker a channel gives PendingClipboard (SetRenderQueue): one thread, jobs in order.
struct PendingWorker {
  std::mutex mutex;std::condition_variable changed;std::deque<std::function<void()>> jobs;bool stopped=false;std::thread thread;
  PendingWorker():thread([this]{for(;;){std::function<void()> job;{std::unique_lock lock(mutex);changed.wait(lock,[this]{return stopped||!jobs.empty();});if(stopped&&jobs.empty())return;job=std::move(jobs.front());jobs.pop_front();}job();}}){}
  bool add(std::function<void()> work){{std::lock_guard lock(mutex);if(stopped)return false;jobs.push_back(std::move(work));}changed.notify_one();return true;}
  void stop(){{std::lock_guard lock(mutex);stopped=true;}changed.notify_all();if(thread.joinable())thread.join();}
  ~PendingWorker(){stop();}
};
// The desktop's copy is a placeholder on the PC clipboard until its data comes (pending clipboard). A paste waits for data still on
// its way at most the render timeout and then goes without, but only that paste: the copy stays, its data keeps coming (pushed since
// the copy, or pulled for that paste, also when the delivery worker could start the pull only after the paste gave up) and the next
// paste gets it at once. A paste after the timeout does not wait again while the data is on its way.
void pendingPasteOutlivesTimeout(){
  const std::vector<uint8_t> fresh{'f','r','e','s','h'},wide{'f',0,'r',0,'e',0,'s',0,'h',0,0,0};
  const std::string digest="d098ab5e44b9aabb755f76d806598f43573c662b35e4a2eab1e312ec9ad195e2";  // SHA-256 of "fresh"
  const auto item=[]{clip::Item out;out.kind="text";out.size=5;return out;};
  const auto timed=[](multitap::PendingClipboard& pending,std::chrono::milliseconds& took){
    const auto at=std::chrono::steady_clock::now();const bool rendered=pending.Render(CF_UNICODETEXT);
    took=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-at);return rendered;
  };
  for(const bool delegated:{false,true}){
    PendingBoard board;PendingWorker worker;
    multitap::PendingClipboard pending(board.access(),std::chrono::milliseconds(150));
    pending.Attach(board.mine);pending.SetRenderQueue([&worker](std::function<void()> work){return worker.add(std::move(work));});
    const auto lease=pending.Begin("qa-pending",1,pending.Observe("qa-pending",1),17,"text");require(lease.has_value());
    require(pending.Bind(*lease,"qa-paste"));
    std::mutex lock;std::vector<uint64_t> asked;std::shared_ptr<clip::PullOffer> offer;
    if(delegated){
      clip::PullHooks hooks;hooks.request=[&](uint64_t id,const std::string&,size_t,uint64_t){std::lock_guard guard(lock);asked.push_back(id);};
      auto policy=pending.DelegatePolicy(*lease);auto current=policy.allowed;
      offer=clip::PullOffer::createContent("qa-paste","text",{item()},std::move(hooks),{},std::move(policy));offer->setCurrentCheck(std::move(current));
      pending.BindDelegate(*lease,"qa-paste",offer);
      worker.add([]{Sleep(250);});  // the worker delivers another copy's data until after the paste gives up
    } else pending.BeginData(*lease,"qa-paste","text",{item()});
    std::chrono::milliseconds took{};
    require(!timed(pending,took)&&took>=std::chrono::milliseconds(140)&&took<std::chrono::milliseconds(1000));
    require(!pending.Unrenderable());
    require(!timed(pending,took)&&took<std::chrono::milliseconds(100));  // no second wait
    Sleep(300);  // the data comes well after the paste gave up
    if(delegated){
      uint64_t id=0;{std::lock_guard guard(lock);require(asked.size()==1);id=asked.front();}
      offer->deliver(id,0,fresh);offer->finish(id,digest);
    } else {pending.Append(*lease,"qa-paste",0,0,fresh);pending.Finish(*lease,"qa-paste",0,digest);(void)pending.Commit(*lease,"qa-paste");}
    bool pasted=false;for(int i=0;i<200&&!pasted;++i){pasted=pending.Render(CF_UNICODETEXT);if(!pasted)Sleep(5);}
    require(pasted&&board.published(CF_UNICODETEXT)==wide);
    {std::lock_guard guard(lock);require(asked.size()==(delegated?1u:0u));}
    pending.Shutdown();worker.stop();pending.Detach();
  }
}
// The paste-pull profile through the production adapter: a large copy is captured as an offer (a small one is not),
// the peer-side adapter publishes it as virtual files on the OLE clipboard of a private window station, and reading a
// FileContents stream pulls the bytes through the adapters' pull API (the session's job, played here by a thread).
void offerRoundTrip(const fs::path& root){
  const auto source=root/L"offer-source";fs::create_directories(source/L"Many");
  std::vector<uint8_t> first(250000);for(size_t i=0;i<first.size();++i)first[i]=uint8_t(i*17);write(source/L"Many"/L"a_first.bin",first);
  for(int i=0;i<300;++i)write(source/L"Many"/(L"f"+std::to_wstring(i)+L".txt"),{uint8_t('a'+i%20)});
  clip::Snapshot board;multitap::ClientClipboardAccess access;
  access.read=[&](HWND,bool,bool){return board;};access.readFormats=[&](HWND,const clip::ReadOptions&){return board;};access.sequence=[&]{return board.sequence;};access.owner=[&]{return board.owner;};
  const HWND mine=reinterpret_cast<HWND>(static_cast<uintptr_t>(0x10)),explorer=reinterpret_cast<HWND>(static_cast<uintptr_t>(0x20));
  multitap::ClientClipboardState offering(root/L"offer-state",access);const std::string scope="qa-offer-scope";
  const auto offer=[&](const char* method,M fields=M{}){fields[V("owner")]=V(scope);return offering.Run(method,fields,mine);};
  const auto serve=[&](const char* method,M fields=M{}){fields[V("owner")]=V(scope);return offering.Serve(method,fields,mine);};
  const M request{{V("formats"),V(true)},{V("pull"),V(true)},{V("offerId"),V(std::string("qa-offer"))}};
  // A small folder stays on the push model (CF_HDROP can be published for any application); a large one is offered.
  board=clip::Snapshot{};board.owner=explorer;board.sequence=5;board.files={source/L"Many"/L"a_first.bin",source/L"Many"/L"f0.txt"};
  require(std::get<M>(offer("capture",request)).count(V("offer"))==0);offer("release");
  board.files={source/L"Many"};
  const auto captured=std::get<M>(offer("capture",request));
  require(std::get<bool>(captured.at(V("offer")))&&std::get<std::string>(captured.at(V("format")))=="tree"&&std::get<int64_t>(captured.at(V("tops")))==1);
  const auto items=std::get<flutter::EncodableList>(captured.at(V("items")));require(items.size()==302);
  for(const auto& value:items){const auto& item=std::get<M>(value);require(item.count(V("mtime"))==1&&std::get<int64_t>(item.at(V("mtime")))>1000000000000&&item.count(V("attrs"))==1);}
  offer("release");  // the end of the transfer keeps the offer
  // The peer's adapter, on the real OLE clipboard of a private window station.
  // The OLE clipboard of the current desktop: this REPLACES the interactive clipboard (set MULTITAP_CLIPBOARD_QA_CURRENT_DESKTOP=1).
  struct Station { HWND owner = nullptr; Station() { owner = CreateWindowExW(0, L"STATIC", L"Multitap client pull QA", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr); require(owner != nullptr); } ~Station() { if (owner) DestroyWindow(owner); } } station;
  require(SUCCEEDED(OleInitialize(nullptr)));
  {
    multitap::ClientClipboardState receiving(root/L"offer-receive");std::atomic<bool> stop{false};std::atomic<size_t> served{0},acks{0};
    const auto receive=[&](const char* method,M fields=M{}){fields[V("owner")]=V(scope);return receiving.Run(method,fields,station.owner);};
    std::atomic<DWORD> ownSequence{0};receiving.SetOwnSequenceSink(&ownSequence);
    const auto published=std::get<M>(receive("publishOffer",M{{V("offerId"),V(std::string("qa-offer"))},{V("items"),V(items)}}));
    require(std::get<int64_t>(published.at(V("sequence")))==int64_t(ownSequence.load())&&ownSequence.load()!=0);
    require(!IsClipboardFormatAvailable(CF_HDROP)&&IsClipboardFormatAvailable(RegisterClipboardFormatW(L"FileGroupDescriptorW")));
    require(served==0&&receiving.TakePullEvents().empty());  // publishing asks for nothing
    // Our own publication is never captured for the peer again.
    require(std::get<M>(receive("capture",M{{V("skipOwn"),V(true)},{V("formats"),V(true)}})).count(V("own"))==1);receive("release");
    std::thread session([&]{
      while(!stop){
        for(const auto& event:receiving.TakePullEvents()){
          if(event.kind=="ack"){++acks;continue;}
          if(event.kind!="request")continue;
          try{
            const auto size=static_cast<uint64_t>(std::get<int64_t>(serve("pullOpen",M{{V("offerId"),V(event.offerId)},{V("index"),V(int64_t(event.index))},{V("offset"),V(int64_t(event.offset))}})));
            for(uint64_t at=event.offset;at<size;){
              const auto count=std::min<uint64_t>(46080,size-at);
              const auto chunk=std::get<std::vector<uint8_t>>(serve("pullRead",M{{V("length"),V(int32_t(count))}}));
              receiving.Pull("pullData",M{{V("rangeId"),V(int64_t(event.rangeId))},{V("offset"),V(int64_t(at))},{V("bytes"),V(chunk)}});at+=count;served+=count;
            }
            const auto digest=std::get<std::string>(serve("pullDigest"));serve("pullClose");
            receiving.Pull("pullEnd",M{{V("rangeId"),V(int64_t(event.rangeId))},{V("digest"),V(digest)}});
          }catch(const std::exception&){receiving.Pull("pullFail",M{{V("rangeId"),V(int64_t(event.rangeId))},{V("reason"),V(std::string("clipboard_selected_file_changed"))}});}
        }
        Sleep(2);
      }
    });
    struct Joiner { std::atomic<bool>& stop; std::thread& thread; ~Joiner() { stop = true; if (thread.joinable()) thread.join(); } } joiner{stop, session};
    IDataObject* data=nullptr;require(SUCCEEDED(OleGetClipboard(&data))&&data);
    FORMATETC descriptor{CLIPFORMAT(RegisterClipboardFormatW(L"FileGroupDescriptorW")),nullptr,DVASPECT_CONTENT,-1,TYMED_HGLOBAL};STGMEDIUM medium{};require(SUCCEEDED(data->GetData(&descriptor,&medium)));
    const auto* group=static_cast<const FILEGROUPDESCRIPTORW*>(GlobalLock(medium.hGlobal));require(group->cItems==302);
    LONG firstIndex=-1;for(UINT i=0;i<group->cItems;++i)if(std::wstring(group->fgd[i].cFileName)==L"Many\\a_first.bin")firstIndex=LONG(i);
    GlobalUnlock(medium.hGlobal);ReleaseStgMedium(&medium);require(firstIndex>=0);
    FORMATETC contents{CLIPFORMAT(RegisterClipboardFormatW(L"FileContents")),nullptr,DVASPECT_CONTENT,firstIndex,TYMED_ISTREAM};STGMEDIUM stream{};require(SUCCEEDED(data->GetData(&contents,&stream))&&stream.pstm);
    std::vector<uint8_t> got(first.size());size_t at=0;
    while(at<got.size()){ULONG count=0;require(SUCCEEDED(stream.pstm->Read(got.data()+at,ULONG(got.size()-at),&count))&&count>0);at+=count;}
    require(got==first);ULONG more=0;uint8_t one=0;require(SUCCEEDED(stream.pstm->Read(&one,1,&more))&&more==0);
    for(int i=0;i<200&&acks==0;++i)Sleep(5);require(acks>0);  // consumption produced cumulative acknowledgements
    // A file changed since the copy fails its stream.
    write(source/L"Many"/L"f1.txt",{'z','z'});
    LONG changedIndex=-1;group=nullptr;require(SUCCEEDED(data->GetData(&descriptor,&medium)));group=static_cast<const FILEGROUPDESCRIPTORW*>(GlobalLock(medium.hGlobal));
    for(UINT i=0;i<group->cItems;++i)if(std::wstring(group->fgd[i].cFileName)==L"Many\\f1.txt")changedIndex=LONG(i);
    GlobalUnlock(medium.hGlobal);ReleaseStgMedium(&medium);require(changedIndex>=0);
    FORMATETC changed{contents.cfFormat,nullptr,DVASPECT_CONTENT,changedIndex,TYMED_ISTREAM};STGMEDIUM bad{};require(SUCCEEDED(data->GetData(&changed,&bad)));
    ULONG none=0;require(FAILED(bad.pstm->Read(&one,1,&none)));
    bad.pstm->Release();stream.pstm->Release();data->Release();
    // The session ends: the published files leave the clipboard.
    receiving.Pull("pullShutdown",M{{V("reason"),V(std::string("clipboard_transport_closed"))}});receive("closeOffers");
    require(!IsClipboardFormatAvailable(RegisterClipboardFormatW(L"FileGroupDescriptorW")));
  }
  offer("closeOffers");rejects([&]{serve("pullOpen",M{{V("offerId"),V(std::string("qa-offer"))},{V("index"),V(int64_t(0))},{V("offset"),V(int64_t(0))}});});
  OleUninitialize();fs::remove_all(root/L"offer-state");fs::remove_all(root/L"offer-receive");fs::remove_all(source);
}
// SHA-256 as the wire has it.
std::string sha256Of(const std::vector<uint8_t>& bytes){
  uint8_t digest[32]{};require(BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,const_cast<PUCHAR>(bytes.data()),ULONG(bytes.size()),digest,sizeof(digest))>=0);
  std::string text;for(const auto byte:digest){char two[3];sprintf_s(two,"%02x",byte);text+=two;}return text;
}
// Files copied in one desktop and pasted in another (desktop-copy-v1): two session windows of this process, each with the channel the
// application makes, on the real OLE clipboard of a window station of this test alone. The desktop the copy was made in is played here.
struct SessionWindow {
  struct Answer{bool done=false,ok=false;std::string code;V value;};
  HWND reply=nullptr;std::unique_ptr<multitap::ClientClipboardChannel> channel;std::string owner;std::vector<multitap::PullEvent> events;
  SessionWindow(const wchar_t* title,const char* session,const fs::path& state):reply(messageWindow(title)),owner(session){
    channel=std::make_unique<multitap::ClientClipboardChannel>(reply,clip::ChangeWatchAccess{},[]{return false;},multitap::ClientClipboardAccess{},state);
    channel->SetPullHandler([this](const multitap::PullEvent& event){events.push_back(event);});
  }
  ~SessionWindow(){channel.reset();DestroyWindow(reply);}
  void send(const char* method,M fields,Answer& answer){
    fields[V("owner")]=V(owner);
    channel->Enqueue(flutter::MethodCall<V>(method,std::make_unique<V>(fields)),std::make_unique<flutter::MethodResultFunctions<V>>(
        [&answer](const V* value){answer.done=true;answer.ok=true;if(value)answer.value=*value;},
        [&answer](const std::string& code,const std::string&,const V*){answer.done=true;answer.code=code;},
        [&answer]{answer.done=true;answer.code="not_implemented";}));
  }
  void turn(){if(channel){channel->DeliverPullEvents();channel->Complete();}}
  static M capture(const char* id,bool own=true,bool files=true){return M{{V("formats"),V(true)},{V("pull"),V(true)},{V("onPaste"),V(true)},{V("deferred"),V(true)},{V("skipOwn"),V(own)},
      {V("allowedText"),V(true)},{V("allowedFiles"),V(files)},{V("offerId"),V(std::string(id))}};}
};
void desktopToDesktop(const fs::path& root){
  wchar_t station[64]{};DWORD length=0;require(GetUserObjectInformationW(GetProcessWindowStation(),UOI_NAME,station,sizeof(station),&length)&&_wcsicmp(station,L"WinSta0")!=0);
  using Answer=SessionWindow::Answer;using namespace std::chrono_literals;
  // What the first desktop holds: a folder with two files (one larger than a window of the relay) and an empty one.
  std::vector<uint8_t> big(5*1024*1024+123);for(size_t i=0;i<big.size();++i)big[i]=uint8_t(i*13+(i>>9));
  const std::vector<std::vector<uint8_t>> files{big,{},{'s','m','a','l','l'}};
  const flutter::EncodableList list{V(M{{V("size"),V(int64_t(0))},{V("kind"),V(std::string("dir"))},{V("name"),V(std::string("\xEB\xAC\xB6\xEC\x9D\x8C"))},{V("attrs"),V(int64_t(0))},{V("mtime"),V(int64_t(1700000000000))}}),
      V(M{{V("size"),V(int64_t(big.size()))},{V("kind"),V(std::string("file"))},{V("name"),V(std::string("\xEB\xAC\xB6\xEC\x9D\x8C/big.bin"))},{V("attrs"),V(int64_t(32))},{V("mtime"),V(int64_t(1700000001000))}}),
      V(M{{V("size"),V(int64_t(0))},{V("kind"),V(std::string("file"))},{V("name"),V(std::string("\xEB\xAC\xB6\xEC\x9D\x8C/empty.txt"))},{V("attrs"),V(int64_t(32))},{V("mtime"),V(int64_t(1700000002000))}}),
      V(M{{V("size"),V(int64_t(5))},{V("kind"),V(std::string("file"))},{V("name"),V(std::string("\xEB\xAC\xB6\xEC\x9D\x8C/small.txt"))},{V("attrs"),V(int64_t(32))},{V("mtime"),V(int64_t(1700000003000))}})};
  auto first=std::make_unique<SessionWindow>(L"QA first desktop","qa-first",root/L"first-state");
  auto second=std::make_unique<SessionWindow>(L"QA second desktop","qa-second",root/L"second-state");
  std::unique_ptr<SessionWindow> third;
  // The first desktop answers its session: the list, and the bytes asked for as far as `flow` lets them go.
  std::atomic<uint64_t> flow{UINT64_MAX};bool answerList=true;std::vector<multitap::PullEvent> asked;size_t cancels=0,listCancels=0;
  std::chrono::milliseconds pace{0};auto lastChunk=std::chrono::steady_clock::now();  // a slow desktop: one chunk each `pace`
  struct Range{uint64_t id=0,at=0,from=0;size_t index=0;};std::deque<Range> wanted;const std::vector<std::vector<uint8_t>>* held=&files;
  const auto desktop=[&]{
    if(!first)return;
    for(const auto& event:std::exchange(first->events,{})){
      if(event.kind=="manifest"||event.kind=="request")asked.push_back(event);
      Answer done;
      if(event.kind=="manifest"&&answerList){first->send("manifestDeliver",M{{V("offerId"),V(event.offerId)},{V("items"),V(list)}},done);require(done.ok);}
      else if(event.kind=="request")wanted.push_back({event.rangeId,event.offset,event.offset,size_t(event.index)});
      else if(event.kind=="cancel"){++cancels;wanted.erase(std::remove_if(wanted.begin(),wanted.end(),[&](const Range& range){return range.id==event.rangeId;}),wanted.end());}
      else if(event.kind=="manifestCancel")++listCancels;
    }
    if(pace>0ms){if(std::chrono::steady_clock::now()-lastChunk<pace)return;lastChunk=std::chrono::steady_clock::now();}
    // One file at a time, in the order asked for, a few chunks a turn.
    for(int chunk=0;chunk<16&&!wanted.empty();++chunk){
      auto& range=wanted.front();const auto& bytes=(*held)[range.index];Answer done;
      if(range.at==bytes.size()){
        first->send("pullEnd",M{{V("rangeId"),V(int64_t(range.id))},{V("digest"),V(sha256Of(std::vector<uint8_t>(bytes.begin()+std::ptrdiff_t(range.from),bytes.end())))}},done);wanted.pop_front();continue;
      }
      const auto count=size_t(std::min<uint64_t>(std::min<uint64_t>(46080,bytes.size()-range.at),flow));if(!count)return;
      first->send("pullData",M{{V("rangeId"),V(int64_t(range.id))},{V("offset"),V(int64_t(range.at))},{V("bytes"),V(std::vector<uint8_t>(bytes.begin()+std::ptrdiff_t(range.at),bytes.begin()+std::ptrdiff_t(range.at+count)))}},done);
      require(done.ok);range.at+=count;if(flow!=UINT64_MAX)flow-=count;if(pace>0ms)return;
    }
  };
  const auto until=[&](const std::function<bool()>& done,std::chrono::milliseconds limit){
    const auto end=std::chrono::steady_clock::now()+limit;
    while(!done()&&std::chrono::steady_clock::now()<end){if(first)first->turn();if(second)second->turn();if(third)third->turn();desktop();if(!done())Sleep(1);}
    return done();
  };
  const auto call=[&](SessionWindow& window,const char* method,M fields,std::chrono::milliseconds limit=5000ms){Answer answer;window.send(method,std::move(fields),answer);require(until([&]{return answer.done;},limit));return answer;};
  const auto open=[&](const char* id,int64_t index,int64_t offset=0){return call(*second,"pullOpen",M{{V("offerId"),V(std::string(id))},{V("index"),V(index)},{V("offset"),V(offset)}});};
  // Reads a file as the second desktop's paste does, a block of 22 chunks at a time.
  const auto paste=[&](const char* id,int64_t index,uint64_t offset=0){
    const auto opened=open(id,index,int64_t(offset));require(opened.ok);const auto size=uint64_t(std::get<int64_t>(opened.value));std::vector<uint8_t> bytes;
    while(offset+bytes.size()<size){
      const auto want=int64_t(std::min<uint64_t>(clip::formatsChunkBytes*clip::readAheadChunks,size-offset-bytes.size()));
      const auto part=call(*second,"pullRead",M{{V("length"),V(want)}},15000ms);if(!part.ok)std::cerr<<id<<" file "<<index<<" at "<<offset+bytes.size()<<": "<<part.code<<'\n';require(part.ok);const auto& block=std::get<std::vector<uint8_t>>(part.value);
      require(int64_t(block.size())==want);bytes.insert(bytes.end(),block.begin(),block.end());
    }
    const auto digest=call(*second,"pullDigest",M{});require(digest.ok);require(std::get<std::string>(digest.value)==sha256Of(bytes));
    require(call(*second,"pullClose",M{}).ok);return bytes;
  };
  const auto publish=[&](const char* id){const auto done=call(*first,"publishOffer",M{{V("offerId"),V(std::string(id))},{V("format"),V(std::string("tree"))},{V("deferred"),V(true)},{V("items"),V(flutter::EncodableList{})},{V("ownProgress"),V(true)},{V("prefetchDepth"),V(int64_t(4))},{V("desktop"),V(std::string("First-PC"))}});require(done.ok);};

  // Copied in the first desktop, then the user goes to the second one: it hears of a copy, and nothing is asked of the first yet.
  publish("copy-1");
  require(std::get<M>(call(*first,"capture",SessionWindow::capture("echo")).value).count(V("own"))==1);
  const auto seen=call(*second,"capture",SessionWindow::capture("relay-1"));require(seen.ok);
  {const auto& made=std::get<M>(seen.value);require(std::get<bool>(made.at(V("deferred")))&&std::get<bool>(made.at(V("offer")))&&std::get<std::string>(made.at(V("format")))=="tree"&&std::get<flutter::EncodableList>(made.at(V("items"))).empty());require(std::get<std::string>(made.at(V("from")))=="First-PC");}
  require(until([]{return false;},150ms)==false&&asked.empty());
  // The administrator's policy of the second desktop counts.
  {const auto refused=call(*second,"capture",SessionWindow::capture("relay-no",true,false));require(!refused.ok&&refused.code=="clipboard_policy_denied");}
  // Pasted there: the first desktop's list, then its bytes, whole and from the middle. The first session knows that it is not its own paste.
  const auto walked=call(*second,"manifestWalk",M{{V("offerId"),V(std::string("relay-1"))},{V("walk"),V(std::string("w1"))}});require(walked.ok);
  {const auto& made=std::get<M>(walked.value);const auto& items=std::get<flutter::EncodableList>(made.at(V("items")));require(items.size()==4&&std::get<int64_t>(made.at(V("tops")))==1);
    for(size_t at=0;at<items.size();++at){const auto& got=std::get<M>(items[at]);const auto& sent=std::get<M>(list[at]);for(const char* field:{"size","kind","name","attrs","mtime"})require(got.at(V(field))==sent.at(V(field)));}}
  require(asked.size()==1&&asked[0].kind=="manifest"&&asked[0].relayed);
  const auto started=std::chrono::steady_clock::now();require(paste("relay-1",0)==big);const auto took=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-started).count();
  require(paste("relay-1",2)==files[2]);
  require(paste("relay-1",0,4*1024*1024)==std::vector<uint8_t>(big.begin()+4*1024*1024,big.end()));
  require(asked.size()>=3&&std::all_of(asked.begin(),asked.end(),[](const auto& event){return event.relayed;}));
  for(const auto& name:{L"first-state",L"second-state"}){std::error_code error;require(!fs::exists(root/name,error)||fs::is_empty(root/name,error));}  // nothing was kept on this PC
  // The list is known now: another capture of the same copy sends it along.
  {const auto again=call(*second,"capture",SessionWindow::capture("relay-2"));require(again.ok);const auto& made=std::get<M>(again.value);
    require(made.count(V("deferred"))==0&&std::get<std::string>(made.at(V("from")))=="First-PC"&&std::get<flutter::EncodableList>(made.at(V("items"))).size()==4&&std::get<int64_t>(made.at(V("tops")))==1);require(paste("relay-2",2)==files[2]);}
  // Cancelled while the first desktop's bytes stall: the read and the close behind it end at once, and the first desktop is told.
  flow=100000;cancels=0;require(open("relay-2",0).ok);
  {Answer read,closed;second->send("pullRead",M{{V("length"),V(int64_t(1000000))}},read);until([]{return false;},200ms);require(!read.done);
    const auto at=std::chrono::steady_clock::now();second->send("pullClose",M{},closed);require(until([&]{return read.done&&closed.done;},2000ms)&&!read.ok&&closed.ok);
    require(std::chrono::steady_clock::now()-at<1000ms);require(until([&]{return cancels>0;},1000ms));}
  flow=UINT64_MAX;require(paste("relay-2",0)==big);  // pasted again
  // A newer copy in the first desktop: the paste that is reading goes on, a new one gets the new copy.
  flow=200000;require(open("relay-2",0).ok);
  {Answer read;second->send("pullRead",M{{V("length"),V(int64_t(1000000))}},read);until([]{return false;},100ms);require(!read.done);
    publish("copy-2");flow=UINT64_MAX;require(until([&]{return read.done;},5000ms)&&read.ok&&std::get<std::vector<uint8_t>>(read.value)==std::vector<uint8_t>(big.begin(),big.begin()+1000000));require(call(*second,"pullClose",M{}).ok);}
  {const auto newer=call(*second,"capture",SessionWindow::capture("relay-3"));require(newer.ok&&std::get<bool>(std::get<M>(newer.value).at(V("deferred"))));}
  // The first desktop never answers the list: the paste there is cancelled at its next step.
  answerList=false;listCancels=0;{Answer waiting,stopped;second->send("manifestWalk",M{{V("offerId"),V(std::string("relay-3"))},{V("walk"),V(std::string("w3"))}},waiting);const auto asking=std::chrono::steady_clock::now();
    // The second desktop is told that it goes on, about once a second.
    require(until([&]{return std::any_of(second->events.begin(),second->events.end(),[](const auto& event){return event.kind=="manifestProgress"&&event.offerId=="relay-3";});},5000ms)&&!waiting.done);
    require(std::chrono::steady_clock::now()-asking>=900ms);
    second->send("manifestCancel",M{{V("walk"),V(std::string("w3"))}},stopped);require(until([&]{return waiting.done;},1000ms)&&waiting.code=="clipboard_cancelled");
    require(until([&]{return listCancels==1;},1500ms));}  // and the first desktop stops making it: nobody waits for it
  answerList=true;
  // Pasted in two desktops at once, from a slow one: they take turns, so neither waits for the other's whole file, and both get it whole.
  {third=std::make_unique<SessionWindow>(L"QA third desktop","qa-third",root/L"third-state");publish("copy-3");
    struct Paste{SessionWindow& window;std::string id;uint64_t size=0;std::vector<uint8_t> bytes;Answer answer;std::chrono::steady_clock::time_point begun{},ended{};
      void next(){answer=Answer{};window.send("pullRead",M{{V("length"),V(int64_t(std::min<uint64_t>(clip::formatsChunkBytes*clip::readAheadChunks,size-bytes.size())))}},answer);}
      bool step(){  // true once the whole file is here
        if(bytes.size()==size)return true;if(!answer.done)return false;
        if(!answer.ok)std::cerr<<id<<" at "<<bytes.size()<<": "<<answer.code<<'\n';require(answer.ok);const auto& block=std::get<std::vector<uint8_t>>(answer.value);
        if(bytes.empty())begun=std::chrono::steady_clock::now();bytes.insert(bytes.end(),block.begin(),block.end());
        if(bytes.size()==size){ended=std::chrono::steady_clock::now();return true;}next();return false;
      }};
    Paste one{*second,"turns-2"},two{*third,"turns-3"};
    for(auto* side:{&one,&two}){
      const auto taken=call(side->window,"capture",SessionWindow::capture(side->id.c_str()));require(taken.ok);
      if(std::get<M>(taken.value).count(V("deferred")))require(call(side->window,"manifestWalk",M{{V("offerId"),V(side->id)},{V("walk"),V("w-"+side->id)}}).ok);
      const auto opened=call(side->window,"pullOpen",M{{V("offerId"),V(side->id)},{V("index"),V(int64_t(0))},{V("offset"),V(int64_t(0))}});require(opened.ok);side->size=uint64_t(std::get<int64_t>(opened.value));}
    pace=25ms;one.next();until([]{return false;},100ms);two.next();
    require(until([&]{const bool a=one.step(),b=two.step();return a&&b;},30000ms));pace=0ms;
    require(one.bytes==big&&two.bytes==big&&two.begun<one.ended);
    std::cout<<"two pastes at once: the second one's first block after "<<std::chrono::duration_cast<std::chrono::milliseconds>(two.begun-one.begun).count()<<" ms, the first one whole after "<<std::chrono::duration_cast<std::chrono::milliseconds>(one.ended-one.begun).count()<<" ms\n";
    for(auto* side:{&one,&two}){const auto digest=call(side->window,"pullDigest",M{});require(digest.ok&&std::get<std::string>(digest.value)==sha256Of(big));require(call(side->window,"pullClose",M{}).ok);}
    third.reset();}
  // Something copied on this PC replaces it: neither window takes that for a desktop's copy.
  {const HWND other=messageWindow(L"QA another program");require(OpenClipboard(other)&&EmptyClipboard());const wchar_t words[]=L"words of this PC";HGLOBAL memory=GlobalAlloc(GMEM_MOVEABLE,sizeof(words));std::memcpy(GlobalLock(memory),words,sizeof(words));GlobalUnlock(memory);
    require(SetClipboardData(CF_UNICODETEXT,memory)&&CloseClipboard());require(!clip::publishedOffer());
    const auto text=call(*second,"capture",SessionWindow::capture("relay-4"));require(text.ok&&std::get<std::string>(std::get<M>(text.value).at(V("format")))=="text");require(call(*second,"release",M{}).ok);
    const auto gone=call(*second,"manifestWalk",M{{V("offerId"),V(std::string("relay-3"))},{V("walk"),V(std::string("w4"))}});DestroyWindow(other);(void)gone;}
  // A long text of the first desktop, which it only offered, is passed on the same way.
  const std::vector<std::vector<uint8_t>> words{std::vector<uint8_t>(400000,uint8_t('k'))};held=&words;asked.clear();
  require(call(*first,"publishOffer",M{{V("offerId"),V(std::string("text-1"))},{V("format"),V(std::string("text"))},{V("items"),V(flutter::EncodableList{V(M{{V("size"),V(int64_t(400000))},{V("kind"),V(std::string("text"))}})})}}).ok);
  {const auto text=call(*second,"capture",SessionWindow::capture("relay-5"));require(text.ok);const auto& made=std::get<M>(text.value);require(std::get<std::string>(made.at(V("format")))=="text"&&std::get<bool>(made.at(V("offer"))));require(paste("relay-5",0)==words[0]);}
  // What a desktop's text or picture really is on this PC: a placeholder, whose bytes come later (a short text) or when something reads
  // it (a long one). The second session reads it as any program does, and waits for the bytes.
  const auto placeholder=[&](int64_t source,const char* request){
    const auto before=call(*first,"observePendingSequence",M{{V("epoch"),V(int64_t(1))}});require(before.ok);
    const auto begun=call(*first,"beginPending",M{{V("epoch"),V(int64_t(1))},{V("expectedLocalSequence"),before.value},{V("sourceSequence"),V(source)},{V("kind"),V(std::string("text"))}});
    require(begun.ok&&std::holds_alternative<M>(begun.value));const auto& made=std::get<M>(begun.value);
    M lease{{V("pendingToken"),made.at(V("token"))},{V("pendingSequence"),made.at(V("sequence"))},{V("pendingSourceSequence"),V(source)},{V("pendingEpoch"),V(int64_t(1))},{V("pendingKind"),V(std::string("text"))},{V("requestId"),V(std::string(request))}};
    const auto bound=call(*first,"bindPending",lease);require(bound.ok&&std::get<bool>(bound.value));return lease;
  };
  {const auto lease=placeholder(7,"words-7");require(!clip::publishedOffer());
    const std::vector<uint8_t> fresh{'f','r','e','s','h'};
    Answer looked;second->send("capture",SessionWindow::capture("relay-7a"),looked);until([]{return false;},150ms);require(!looked.done);
    M begin=lease,append=lease,finish=lease;begin[V("format")]=V(std::string("text"));begin[V("items")]=V(flutter::EncodableList{V(M{{V("size"),V(int64_t(5))}})});require(call(*first,"begin",begin).ok);
    append[V("index")]=V(int64_t(0));append[V("offset")]=V(int64_t(0));append[V("bytes")]=V(fresh);require(call(*first,"append",append).ok);
    finish[V("index")]=V(int64_t(0));finish[V("digest")]=V(sha256Of(fresh));require(call(*first,"finish",finish).ok&&call(*first,"commit",lease).ok);
    require(until([&]{return looked.done;},2000ms));if(!looked.ok)std::cerr<<"short text: "<<looked.code<<'\n';require(looked.ok);const auto& made=std::get<M>(looked.value);
    require(std::get<std::string>(made.at(V("format")))=="text"&&made.count(V("from"))==0);
    const auto bytes=call(*second,"sourceChunk",M{{V("index"),V(int64_t(0))},{V("offset"),V(int64_t(0))},{V("length"),V(int64_t(5))}});if(!bytes.ok)std::cerr<<"text bytes: "<<bytes.code<<'\n';require(bytes.ok&&std::get<std::vector<uint8_t>>(bytes.value)==fresh);require(call(*second,"release",M{}).ok);
    require(std::get<M>(call(*first,"capture",SessionWindow::capture("echo-7")).value).count(V("own"))==1);}
  {asked.clear();M offer=placeholder(8,"words-8");offer[V("offerId")]=V(std::string("words-8"));offer[V("format")]=V(std::string("text"));offer[V("items")]=V(flutter::EncodableList{V(M{{V("size"),V(int64_t(400000))},{V("kind"),V(std::string("text"))}})});
    require(call(*first,"publishPendingOffer",offer).ok&&asked.empty());
    const auto text=call(*second,"capture",SessionWindow::capture("relay-8a"),6000ms);if(!text.ok)std::cerr<<"long text: "<<text.code<<'\n';require(text.ok&&asked.size()==1);const auto& made=std::get<M>(text.value);
    require(std::get<std::string>(made.at(V("format")))=="text"&&std::get<int64_t>(std::get<M>(std::get<flutter::EncodableList>(made.at(V("items"))).at(0)).at(V("size")))==400000);
    const auto start=call(*second,"sourceChunk",M{{V("index"),V(int64_t(0))},{V("offset"),V(int64_t(0))},{V("length"),V(int64_t(4096))}});require(start.ok&&std::get<std::vector<uint8_t>>(start.value)==std::vector<uint8_t>(4096,uint8_t('k')));require(call(*second,"release",M{}).ok);}
  held=&files;
  // The first desktop's window closes while its bytes are waited for: the paste is told that the copy is gone.
  publish("copy-6");require(call(*second,"capture",SessionWindow::capture("relay-6")).ok);require(call(*second,"manifestWalk",M{{V("offerId"),V(std::string("relay-6"))},{V("walk"),V(std::string("w6"))}}).ok);
  flow=50000;require(open("relay-6",0).ok);
  {Answer read;second->send("pullRead",M{{V("length"),V(int64_t(1000000))}},read);until([]{return false;},100ms);require(!read.done);wanted.clear();first.reset();require(until([&]{return read.done;},1000ms)&&!read.ok&&read.code=="clipboard_offer_expired");}
  require(call(*second,"pullClose",M{}).ok&&!clip::publishedOffer());
  // The second desktop's window closes while it waits: at once.
  flow=50000;first=std::make_unique<SessionWindow>(L"QA first desktop","qa-first",root/L"first-state");
  publish("copy-7");require(call(*second,"capture",SessionWindow::capture("relay-7")).ok);require(call(*second,"manifestWalk",M{{V("offerId"),V(std::string("relay-7"))},{V("walk"),V(std::string("w7"))}}).ok&&open("relay-7",0).ok);
  {Answer read;second->send("pullRead",M{{V("length"),V(int64_t(1000000))}},read);until([]{return false;},100ms);require(!read.done);const auto at=std::chrono::steady_clock::now();second.reset();require(std::chrono::steady_clock::now()-at<1000ms&&read.done&&!read.ok);}
  // Both windows gone while the other still held the copy: opened and closed in either order, many times, with a read under way.
  for(int round=0;round<30;++round){
    flow=UINT64_MAX;asked.clear();wanted.clear();if(!first)first=std::make_unique<SessionWindow>(L"QA first desktop","qa-first",root/L"first-state");
    second=std::make_unique<SessionWindow>(L"QA second desktop","qa-second",root/L"second-state");publish("copy-8");
    require(call(*second,"capture",SessionWindow::capture("relay-8")).ok&&call(*second,"manifestWalk",M{{V("offerId"),V(std::string("relay-8"))},{V("walk"),V(std::string("w8"))}}).ok&&open("relay-8",0).ok);
    Answer read;second->send("pullRead",M{{V("length"),V(int64_t(1000000))}},read);until([]{return false;},std::chrono::milliseconds(round%7));
    wanted.clear();if(round%2){first.reset();require(until([&]{return read.done;},1500ms));}second.reset();require(read.done);
  }
  first.reset();if(OpenClipboard(nullptr)){EmptyClipboard();CloseClipboard();}std::cout<<"desktop to desktop: "<<big.size()<<" bytes in "<<took<<" ms\n";
  for(const auto& name:{L"first-state",L"second-state",L"third-state"}){std::error_code error;fs::remove_all(root/name,error);}
}
}
// Only for a clipboard of this test's own (never WinSta0's).
void emptyOwnClipboard(){if(OpenClipboard(nullptr)){EmptyClipboard();CloseClipboard();}}
// What automatic sharing asks Windows itself (is a protected copy on the clipboard) has to be this test's own clipboard too, not the one
// of whoever uses this computer. An unnamed window station needs no privilege; it has a clipboard of its own and goes with the process.
void leaveTheUsersClipboard(){
  const HWINSTA station=CreateWindowStationW(nullptr,0,WINSTA_ALL_ACCESS,nullptr);require(station&&SetProcessWindowStation(station));
  const HDESK desktop=CreateDesktopW(L"ClipboardOnly",nullptr,nullptr,0,GENERIC_ALL,nullptr);require(desktop&&SetThreadDesktop(desktop));
  // One unnamed window station serves the whole logon: a browser's sandbox holds it open, and what an earlier run left is still there.
  wchar_t name[64]{};DWORD length=0;require(GetUserObjectInformationW(station,UOI_NAME,name,sizeof(name),&length)&&_wcsicmp(name,L"WinSta0")!=0);
  emptyOwnClipboard();require(CountClipboardFormats()==0);
}
bool asked(const wchar_t* name){wchar_t flag[8]{};return GetEnvironmentVariableW(name,flag,8)&&flag[0]==L'1';}
int wmain(int argc,wchar_t** argv){try{
  if(asked(L"MULTITAP_CLIPBOARD_QA_SUBSTITUTED_ONLY"))leaveTheUsersClipboard();
  require(argc==2);const auto root=fs::absolute(argv[1]);require(root.filename().wstring().rfind(L"run-",0)==0&&!fs::exists(root));fs::create_directories(root);
  std::vector<uint8_t> bytes(150123);for(size_t i=0;i<bytes.size();i++)bytes[i]=static_cast<uint8_t>(i*31%251);write(root/L"한글 파일.bin",bytes);write(root/L"empty.txt",{});
  pasteKeepsPeerContent(root,{root/L"한글 파일.bin",root/L"empty.txt"});
  formatsRoundTrip(root);
  flatChunkSizes(root);
  claimBeforeCommit(root);
  onPasteCapture(root);
  droppedFiles(root);
  draggedFiles(root);
  handedFiles(root);
  servedSelection(root);
  channelServeWindow(root);
  stagingStops(root);
  virtualCopyLater(root);
  virtualCopyReadOnPaste(root);
  channelVirtualCopy(root);
  pullWaitsBehindAList();
  channelCloseStopsStaging(root);
  channelCloseOverAStalledRead(root);
  channelOwnWriteBeforeItsNumber(root);
  channelStopCapture(root);
  pendingPasteOutlivesTimeout();
  // The real clipboard calls, only where the clipboard is this test's own.
  if(asked(L"MULTITAP_CLIPBOARD_QA_SUBSTITUTED_ONLY"))desktopToDesktop(root);
  // MULTITAP_CLIPBOARD_QA_SUBSTITUTED_ONLY=1: the scenarios above run on substituted clipboards, so a normal user (no window-station
  // privilege) can run them without touching the real clipboard.
  { if (asked(L"MULTITAP_CLIPBOARD_QA_SUBSTITUTED_ONLY")) { for (const auto& entry : fs::directory_iterator(root)) if (entry.path().filename().wstring().rfind(L"receive", 0) == 0) fs::remove_all(entry.path()); fs::remove_all(root); std::cout << "{\"passed\":true,\"substitutedClipboardsOnly\":true,\"flatChunkSizes\":true}\n"; return 0; } }
  { wchar_t flag[8]{}; if (GetEnvironmentVariableW(L"MULTITAP_CLIPBOARD_QA_CURRENT_DESKTOP", flag, 8) && flag[0] == L'1') { offerRoundTrip(root); fs::remove_all(root); std::cout << "{\"passed\":true,\"pasteExtractionAdapter\":true,\"currentDesktopOnly\":true}\n"; return 0; } }
  std::vector<fs::path> received;
  {
    Isolated own;multitap::ClientClipboardState state(root/L"receive");
    const std::string scope="qa-client-scope",id="qa-request";
    auto call=[&](const char* method,M fields=M{}){fields[V("owner")]=V(scope);return state.Run(method,fields,own.owner);};
    const M request{{V("requestId"),V(id)}};
    const auto capture=[&]{return std::get<M>(call("capture"));};
    const auto transfer=[&](const M& captured){
      const auto format=std::get<std::string>(captured.at(V("format")));const auto items=std::get<flutter::EncodableList>(captured.at(V("items")));
      M begin=request;begin[V("format")]=V(format);begin[V("items")]=V(items);call("begin",begin);
      for(size_t index=0;index<items.size();index++){
        const auto item=std::get<M>(items[index]);const auto size=std::get<int64_t>(item.at(V("size")));uint64_t offset=0;
        while(offset<static_cast<uint64_t>(size)){
          M source{{V("index"),V(static_cast<int64_t>(index))},{V("offset"),V(static_cast<int64_t>(offset))},{V("length"),V(int32_t(32768))}};
          const auto chunk=std::get<std::vector<uint8_t>>(call("sourceChunk",source));require(!chunk.empty());
          M append=request;append[V("index")]=V(static_cast<int64_t>(index));append[V("offset")]=V(static_cast<int64_t>(offset));append[V("bytes")]=V(chunk);call("append",append);offset+=chunk.size();
        }
        M finish=request;finish[V("index")]=V(static_cast<int64_t>(index));finish[V("digest")]=call("sourceDigest",{{V("index"),V(static_cast<int64_t>(index))}});call("finish",finish);
      }
      call("commit",request);call("cancel");call("release");
    };
    const std::wstring text=L"한글 abc\r\n줄 바꿈 \U0001F4BB";clip::putText(own.owner,text);transfer(capture());require(clip::read(own.owner).text==text);
    const std::wstring large(32768,L'한');clip::putText(own.owner,large);transfer(capture());require(clip::read(own.owner).text==large);
    clip::putFiles(own.owner,{root/L"한글 파일.bin",root/L"empty.txt"});transfer(capture());received=clip::read(own.owner).files;require(received.size()==2);
    clip::FileSource source(received[0]);std::vector<uint8_t> actual;for(;;){const auto part=source.next();if(part.empty())break;actual.insert(actual.end(),part.begin(),part.end());}require(actual==bytes);
    // Another window (Explorer after a paste) listing exactly the received
    // files is still the peer's content; a different list is new content.
    {const HWND other=CreateWindowExW(0,L"STATIC",L"Other clipboard owner",0,0,0,0,0,HWND_MESSAGE,nullptr,GetModuleHandleW(nullptr),nullptr);require(other!=nullptr);
      const M automatic{{V("skipOwn"),V(true)}};
      clip::putFiles(other,received);require(std::get<M>(call("capture",automatic)).count(V("own"))==1);call("release");
      clip::putFiles(other,{received[0]});require(std::get<M>(call("capture",automatic)).count(V("own"))==0);call("release");
      clip::putFiles(own.owner,received);DestroyWindow(other);}
    // Invalid hash/order and cancellation leave the already published clipboard.
    M begin=request;begin[V("format")]=V("text");begin[V("items")]=V(flutter::EncodableList{V(M{{V("size"),V(int64_t(3))}})});call("begin",begin);
    M append=request;append[V("index")]=V(0);append[V("offset")]=V(1);append[V("bytes")]=V(std::vector<uint8_t>{'a'});rejects([&]{call("append",append);});
    append[V("offset")]=V(0);append[V("bytes")]=V(std::vector<uint8_t>{'a','b','c'});call("append",append);
    M finish=request;finish[V("index")]=V(0);finish[V("digest")]=V(std::string(64,'0'));rejects([&]{call("finish",finish);});call("cancel");require(clip::read(own.owner).files==received);
    begin[V("format")]=V("files");begin[V("items")]=V(flutter::EncodableList{V(M{{V("name"),V("../bad")},{V("size"),V(int64_t(1))}})});rejects([&]{call("begin",begin);});call("cancel");
    // ReadOptions::foreignOnly (the file-serving thread's read) leaves what a window of this process owns unread, so none of its delayed
    // formats is rendered for it; a copy no window of ours owns is read as always.
    {clip::ReadOptions foreign;foreign.text=false;foreign.foreignOnly=true;std::string refused;
      clip::putFiles(own.owner,received);
      try{clip::read(own.owner,foreign);}catch(const std::exception& failure){refused=failure.what();}
      require(refused=="unsupported_clipboard_format"&&clip::read(own.owner,clip::ReadOptions{false,true}).files==received);
      const HWND gone=messageWindow(L"Closed clipboard owner");clip::putFiles(gone,received);DestroyWindow(gone);
      require(GetClipboardOwner()==nullptr&&clip::read(own.owner,foreign).files==received);}  // the copy stays; no window owns it
    // A virtual copy (a zip folder, a phone) replaced while it is staged: the read stops at once with clipboard_changed (the staging
    // went on to the end of the copy before the check refused it). This thread serves the data object (its apartment) meanwhile.
    {require(SUCCEEDED(OleInitialize(nullptr)));
      // A data object set by a thread, and its emptying, are owned by a window of that thread (ClientClipboardChannel knows its own
      // writes by this), which is none of the windows the thread made itself.
      {auto* object=slowVirtualCopy();require(SUCCEEDED(OleSetClipboard(object)));object->Release();
        HWND holder=GetClipboardOwner();DWORD process=0;
        require(holder&&holder!=own.owner&&GetWindowThreadProcessId(holder,&process)==GetCurrentThreadId()&&process==GetCurrentProcessId());
        require(OleSetClipboard(nullptr)==S_OK);holder=GetClipboardOwner();process=0;
        require(holder&&GetWindowThreadProcessId(holder,&process)==GetCurrentThreadId()&&process==GetCurrentProcessId());}
      auto* slow=slowVirtualCopy();require(SUCCEEDED(OleSetClipboard(slow)));slow->Release();
      clip::ReadOptions staging;staging.virtualFiles=clip::VirtualStageOptions{};staging.virtualFiles->parent=root/L"stage-read";staging.virtualFiles->bounds=clip::Bounds::scale();
      std::string failure;std::atomic<bool> done{false};std::chrono::steady_clock::duration took{};
      std::thread reading([&]{const auto start=std::chrono::steady_clock::now();try{clip::read(own.owner,staging);}catch(const std::exception& error){failure=error.what();}took=std::chrono::steady_clock::now()-start;done=true;});
      pumpFor(std::chrono::milliseconds(300));clip::putText(own.owner,L"newer");
      for(int i=0;i<500&&!done;++i)pumpFor(std::chrono::milliseconds(20));
      reading.join();require(failure=="clipboard_changed"&&took<std::chrono::milliseconds(1500));
      require(stageDropped(root/L"stage-read",[]{pumpFor(std::chrono::milliseconds(10));}));
      // The same read stopped by its caller (the window closing) while the copy stays: clipboard_cancelled at once.
      slow=slowVirtualCopy();require(SUCCEEDED(OleSetClipboard(slow)));slow->Release();
      std::atomic<bool> closing{false};staging.virtualFiles->stop=[&]{return closing.load();};failure.clear();done=false;
      std::thread stopped([&]{const auto start=std::chrono::steady_clock::now();try{clip::read(own.owner,staging);}catch(const std::exception& error){failure=error.what();}took=std::chrono::steady_clock::now()-start;done=true;});
      pumpFor(std::chrono::milliseconds(300));closing=true;
      for(int i=0;i<500&&!done;++i)pumpFor(std::chrono::milliseconds(20));
      stopped.join();require(failure=="clipboard_cancelled"&&took<std::chrono::milliseconds(1500));
      require(stageDropped(root/L"stage-read",[]{pumpFor(std::chrono::milliseconds(10));}));
      // A copy that is not small: copying it reads none of its files, its paste does (clipboard::read with VirtualStageOptions::eager,
      // then stageVirtualFiles from the clipboard), also when something else is copied on the way. A copy no longer there is refused.
      staging.virtualFiles->stop={};staging.virtualFiles->eager=clip::VirtualStageOptions::Eager{clip::eagerManifestEntries,clip::eagerManifestBytes,std::chrono::milliseconds(20000),std::chrono::milliseconds(20000)};
      auto* archive=new vsrc::Source({virtualItem(L"large.bin",17*1024*1024,true,5)});require(SUCCEEDED(OleSetClipboard(archive)));
      clip::Snapshot copied;std::shared_ptr<clip::StagedSource> pasted;
      const auto aside=[&](const std::function<void()>& work,const std::function<void()>& meanwhile={}){failure.clear();done=false;std::thread run([&]{try{work();}catch(const std::exception& error){failure=error.what();}done=true;});
        if(meanwhile)meanwhile();for(int i=0;i<1500&&!done;++i)pumpFor(std::chrono::milliseconds(20));run.join();};
      aside([&]{copied=clip::read(own.owner,staging);});
      require(failure.empty()&&copied.virtualLater&&copied.files.empty()&&!copied.staged&&archive->contentCalls==0&&copied.sequence==GetClipboardSequenceNumber());
      clip::VirtualStageOptions paste;paste.parent=root/L"stage-read";paste.bounds=clip::Bounds::scale();paste.expectedSequence=copied.sequence;
      aside([&]{pasted=clip::stageVirtualFiles(nullptr,paste);},[&]{pumpFor(std::chrono::milliseconds(300));require(!done&&archive->contentCalls==1);clip::putText(own.owner,L"copied meanwhile");});
      require(failure.empty()&&pasted&&pasted->bytes==17*1024*1024&&pasted->files==1);pasted.reset();
      aside([&]{pasted=clip::stageVirtualFiles(nullptr,paste);});require(failure=="clipboard_offer_expired"&&!pasted);
      archive->Release();require(stageDropped(root/L"stage-read",[]{pumpFor(std::chrono::milliseconds(10));}));
      require(SUCCEEDED(OleSetClipboard(nullptr)));fs::remove_all(root/L"stage-read");OleUninitialize();}
    clip::putText(own.owner,L"done");
  }
  require(clip::expireFiles(root/L"receive",received));
  // Only our validated test directory is removed, after all station handles close.
  for(const auto& entry:fs::directory_iterator(root/L"receive")){require(entry.is_regular_file()&&entry.path().filename().wstring().rfind(L"completed-",0)==0);fs::remove(entry.path());}
  fs::remove(root/L"receive");fs::remove(root/L"한글 파일.bin");fs::remove(root/L"empty.txt");fs::remove(root);
  std::cout<<"{\"passed\":true,\"productionClientClipboardAdapter\":true,\"isolatedWindowStation\":true,\"interactiveClipboardRead\":false,\"interactiveClipboardWritten\":false,\"unicodeMaxUnits\":32768,\"utf8Bytes\":98304,\"actualFileDropRoundtrip\":true,\"fileBytes\":150123,\"emptyFile\":true,\"hashAndOffsetRejection\":true,\"cancelPreservedCompletedPaths\":true,\"remoteConnection\":false}\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
