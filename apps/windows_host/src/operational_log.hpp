#pragma once
#include "machine.hpp"
#include "stream_observability.hpp"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <initializer_list>
#include <iomanip>
#include <sstream>
#include <map>
#include <mutex>
#include <thread>
#include <vector>
namespace host {
inline bool operationalLogEnabled=false;
inline bool hostLogEvent(const std::string& name) {
  static const std::set<std::string> allowed{"installerStart","installerStage","installerResult","displayObserved","driverPreserved","driverInstall","displayConfigure","modeCatalog","serviceState","brokerState","hostAction"};
  return allowed.count(name)!=0;
}
inline bool hostLogField(const std::string& name) {
  static const std::set<std::string> allowed{"ok","action","stage","installed","started","active","owned","pending","recovery","reboot","remote","monitors","running","registered","online","width","height","error","changed","restartAttempted",
    "expected","missing","missingOwned","fallback","consoleExpected","consoleActive","stale","remapped",
    // hostAction 240: media packets the broker channel's send queue skipped.
    "dropped",
    // hostAction 253 (clipboard_diagnostic.hpp): format, item count, KiB and the internal cause of a clipboard transfer.
    "format","items","kib","cause","win32",
    // hostAction 200 stage 10 (connect_stages.hpp): a stream start's stages in ms.
    "admitMs","workerMs","displayMs","displaySdkMs","displaySettleMs","displayRounds","mediaMs","frameMs",
    // ... and inside mediaMs, the session worker's own steps (media_start_stages.hpp).
    "mediaPreMs","mediaDeviceMs","mediaCaptureMs","mediaWgcMs","mediaEncoderMs","mediaSetupMs","mediaAudioMs","mediaWorkerMs","mediaWarm",
    "mediaCapGdiMs","mediaCapDeviceMs","mediaCapItemMs","mediaCapPoolMs","mediaCapSessionMs","mediaCapStartMs","mediaEncoderOpenMs","mediaEarly","mediaCapListMs","mediaCapHold",
    // hostAction 274 (boot_timeline.hpp): Windows uptime at service start and each boot stage in ms after it.
    "uptimeMs","configMs","brokerMs","virtualDisplayMs","logonMs","sessionWorkerMs","readyMs",
    // hostAction 275 (process_exit_record.hpp): how long the process that ended had run.
    "runSeconds",
    // hostAction 286 (windows_stop_record.hpp): the graphics card at the start after Windows stopped.
    "graphicsVendor","graphicsDevice","graphicsDriver",
    // hostAction 303 (live_report.hpp): when Windows wrote a report about itself, and how long before the row that was.
    "reportUtc","reportAgeSeconds",
    // hostAction 314 (crash_report.hpp, crash_stack.hpp): where a program of the Host crashed, and how it had got there.
    "moduleOffset","moduleBuild","hostVersion","frame","module1","offset1","module2","offset2","module3","offset3","module4","offset4"};
  return allowed.count(name)!=0;
}
inline bool hostLogBoolean(const std::string& name) {
  static const std::set<std::string> numbers{"action","stage","monitors","width","height","error","expected","missing","missingOwned","fallback","stale","dropped","format","items","kib","cause","win32","admitMs","workerMs","displayMs","displaySdkMs","displaySettleMs","displayRounds","mediaMs","frameMs",
    "mediaPreMs","mediaDeviceMs","mediaCaptureMs","mediaWgcMs","mediaEncoderMs","mediaSetupMs","mediaAudioMs","mediaWorkerMs","mediaWarm",
    "mediaCapGdiMs","mediaCapDeviceMs","mediaCapItemMs","mediaCapPoolMs","mediaCapSessionMs","mediaCapStartMs","mediaEncoderOpenMs","mediaEarly","mediaCapListMs","mediaCapHold",
    "uptimeMs","configMs","brokerMs","virtualDisplayMs","logonMs","sessionWorkerMs","readyMs","runSeconds",
    "graphicsVendor","graphicsDevice","graphicsDriver","reportUtc","reportAgeSeconds",
    "moduleOffset","moduleBuild","hostVersion","frame","module1","offset1","module2","offset2","module3","offset3","module4","offset4"};
  return numbers.count(name)==0;
}
inline std::string hostLogTime() {
  SYSTEMTIME now{};GetSystemTime(&now);char text[32]{};
  sprintf_s(text,"%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",now.wYear,now.wMonth,now.wDay,now.wHour,now.wMinute,now.wSecond,now.wMilliseconds);
  return text;
}
inline bool safeHostLogTime(const std::string& value) {
  if(value.size()!=24||value[4]!='-'||value[7]!='-'||value[10]!='T'||value[13]!=':'||value[16]!=':'||value[19]!='.'||value[23]!='Z')return false;
  for(size_t i=0;i<value.size();++i)if(i!=4&&i!=7&&i!=10&&i!=13&&i!=16&&i!=19&&i!=23&&(value[i]<'0'||value[i]>'9'))return false;
  return true;
}
inline bool hostObservationSession(const std::string& value) {
  if(value.size()!=36)return false;
  for(size_t n=0;n<value.size();++n){const char c=value[n];if(n==8||n==13||n==18||n==23){if(c!='-')return false;}else if(!((c>='0'&&c<='9')||(c>='a'&&c<='f')||(c>='A'&&c<='F')))return false;}
  return true;
}
inline std::string safeHostObservationLogRecord(const Json& value) {
  const auto source=value.get("source").string(),session=value.get("sessionId").string(),time=value.get("time").string();
  if(value.get("event").string()!="streamObservation"||value.get("aggregation").string()!="latest-snapshot"||!safeHostLogTime(time)||!hostObservationSession(session)||(source!="host-service"&&source!="host-worker"))return {};
  const auto integer=[](const Json& item,uint64_t maximum)->std::optional<uint64_t>{const auto* n=std::get_if<double>(&item.value);if(!n||!std::isfinite(*n)||*n<0||*n>maximum||std::floor(*n)!=*n)return {};return uint64_t(*n);};
  const auto window=integer(value.get("windowMs"),4294967295),samples=integer(value.get("samples"),4096),dropped=integer(value.get("droppedRecords"),4294967295);
  const auto* final=std::get_if<bool>(&value.get("final").value);if(!window||!samples||!*samples||!dropped||!final)return {};
  const bool tracks=!std::holds_alternative<std::nullptr_t>(value.get("topologyEpoch").value);
  const auto epoch=integer(value.get(tracks?"topologyEpoch":"epoch"),tracks?4294967295ULL:65535ULL);
  if(!epoch||(tracks&&!std::holds_alternative<std::nullptr_t>(value.get("epoch").value)))return {};
  const auto* fields=std::get_if<Json::Object>(&value.get("values").value);if(!fields)return {};
  std::string metrics="{";
  for(const auto& [key,item]:*fields){const auto maximum=hostObservationMaximum(key);const bool worker=key=="workerCpuPct10"||key=="readbackUs"||key=="readbackMaxUs";
    if(!maximum||worker!=(source=="host-worker"))continue;const auto number=integer(item,*maximum);if(!number)continue;
    if(metrics.size()>1)metrics+=',';metrics+=jsonQuote(key)+':'+std::to_string(*number);
  }
  if(metrics.size()==1)return {};
  return "{\"time\":"+jsonQuote(time)+",\"event\":\"streamObservation\",\"aggregation\":\"latest-snapshot\",\"source\":"+jsonQuote(source)+",\"sessionId\":"+jsonQuote(session)+
    (tracks?",\"topologyEpoch\":":",\"epoch\":")+std::to_string(*epoch)+",\"windowMs\":"+std::to_string(*window)+",\"samples\":"+std::to_string(*samples)+
    ",\"droppedRecords\":"+std::to_string(*dropped)+",\"final\":"+(*final?"true":"false")+",\"values\":"+metrics+"}}";
}
inline std::string safeHostLogRecord(const Json& value) {
  const auto event=value.get("event").string(),time=value.get("time").string();
  if(event=="streamObservation")return safeHostObservationLogRecord(value);
  const auto* fields=std::get_if<Json::Object>(&value.get("values").value);
  if(!hostLogEvent(event)||!safeHostLogTime(time)||!fields)return {};
  std::string data="{";
  for(const auto& [name,field]:*fields) {
    if(!hostLogField(name))continue;
    std::string encoded;
    if(const auto* bit=std::get_if<bool>(&field.value))encoded=*bit?"true":"false";
    else if(const auto* number=std::get_if<double>(&field.value);number&&std::isfinite(*number)&&std::floor(*number)==*number&&std::abs(*number)<=4294967295.0)encoded=std::to_string(static_cast<int64_t>(*number));
    else continue;
    if(data.size()>1)data+=',';data+=jsonQuote(name)+':'+encoded;
  }
  return "{\"time\":"+jsonQuote(time)+",\"event\":"+jsonQuote(event)+",\"values\":"+data+"}}";
}
// The file's lock in this process: held for as long as the disk takes.
inline std::mutex& hostLogProcessMutex(){static std::mutex mutex;return mutex;}
// Caller holds the process lock. Both legacy events and async observations use
// this same cross-process gate, rotation and trusted-file checks.
inline bool appendHostLogRecordLocked(const std::string& line) {
  if(!operationalLogEnabled||line.empty()||line.size()>2048)return false;
  const auto directory=machineDirectory();if(!trustedMachineFile(directory))return false;
  WinHandle gate(CreateMutexW(nullptr,FALSE,L"Global\\MultitapHost.OperationalLog"));if(!gate.value)return false;
  const DWORD wait=WaitForSingleObject(gate.value,100);if(wait!=WAIT_OBJECT_0&&wait!=WAIT_ABANDONED)return false;
  struct Unlock{HANDLE handle;~Unlock(){ReleaseMutex(handle);}} unlock{gate.value};
  const auto path=directory/L"events.jsonl",prior=directory/L"events.previous.jsonl";
  const auto attributes=GetFileAttributesW(path.c_str());
  if(attributes!=INVALID_FILE_ATTRIBUTES&&!trustedMachineFile(path))return false;
  if(std::filesystem::exists(path)&&std::filesystem::file_size(path)>64000){
    if(std::filesystem::exists(prior)&&!trustedMachineFile(prior))return false;
    if(!MoveFileExW(path.c_str(),prior.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))return false;
  }
  WinHandle output(CreateFileW(path.c_str(),FILE_APPEND_DATA|FILE_READ_ATTRIBUTES,FILE_SHARE_READ,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
  if(output.value==INVALID_HANDLE_VALUE||!output.value||!trustedMachineFile(path))return false;
  BY_HANDLE_FILE_INFORMATION info{};if(!GetFileInformationByHandle(output.value,&info)||(info.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY))||info.nNumberOfLinks!=1)return false;
  const auto record=line+'\n';DWORD wrote=0;
  if(!WriteFile(output.value,record.data(),DWORD(record.size()),&wrote,nullptr)||wrote!=record.size())return false;
  FlushFileBuffers(output.value);return true;
}
// journal-thread-v1: every row is on the disk before the next one is begun, and a busy disk takes seconds for that. The threads
// that hand on the picture, answer the client or run the service's loop write rows too, and stood still for as long. In the
// service one thread writes them all; whoever has a row only leaves it here. In every other process (the installer, the settings
// app, the service before and after) the writer does not run, and the row is written where it is made.
class HostLogWriter {
 public:
  struct Row { std::string event,fields,record; };
  using Write=std::function<bool(const std::string& record)>;
  // What a stuck disk may leave here; the oldest rows go first then.
  static constexpr size_t most=512;
  static constexpr int tries=3;
  // Once per process at a time. Without a thread the rows are written where they are made, as before.
  void start(Write write) noexcept {
    try{
      std::lock_guard lock(mutex_);if(running_||thread_.joinable())return;
      write_=std::move(write);ending_=false;thread_=std::thread([this]{run();});running_=true;
    }catch(...){ }
  }
  // Every row left until now is written first. Rows after it are written where they are made.
  void stop() noexcept {
    try{{std::lock_guard lock(mutex_);if(!thread_.joinable())return;ending_=true;}wake_.notify_all();thread_.join();}catch(...){ }
  }
  // False: written by nobody else, so the caller does it. A row that repeats the event's last one is not one (`once`).
  enum class Left { repeated, taken, yours };
  Left leave(Row& row,bool once) {
    std::lock_guard lock(mutex_);
    if(once&&last_[row.event]==row.fields)return Left::repeated;
    row.record="{\"time\":"+jsonQuote(hostLogTime())+",\"event\":"+jsonQuote(row.event)+",\"values\":"+row.fields+"}";
    last_[row.event]=row.fields;
    if(!running_)return Left::yours;
    // (A row pushed out was never said: the same one is news again.)
    if(rows_.size()>=most){forget(rows_.front());rows_.pop_front();++lost_;--unwritten_;}
    rows_.push_back(row);++unwritten_;wake_.notify_one();return Left::taken;
  }
  // It could not be written: the same row is news the next time.
  void unwritten(const Row& row) {
    std::lock_guard lock(mutex_);++lost_;forget(row);
  }
  uint64_t lost()const{std::lock_guard lock(mutex_);return lost_;}
  // Waits, not for longer than this, until every row left here is on the disk: before the service says "stopped", after which the
  // process may be gone, and in the crash filter. Takes no lock, since the thread that crashed may hold it.
  bool written(uint32_t limitMs)const noexcept {
    for(uint32_t waited=0;unwritten_.load();waited+=10){if(waited>=limitMs)return false;Sleep(10);}
    return true;
  }
 private:
  void run() noexcept {
    for(;;){
      Row row;
      {std::unique_lock lock(mutex_);wake_.wait(lock,[&]{return ending_||!rows_.empty();});
        // From here on nobody leaves a row: the last one is taken under the same lock that says so.
        if(rows_.empty()){running_=false;return;}
        row=std::move(rows_.front());rows_.pop_front();}
      bool written=false;
      // Another process may have the file for a moment.
      for(int n=0;n<tries&&!written;++n){if(n)std::this_thread::sleep_for(std::chrono::milliseconds(50));try{written=write_(row.record);}catch(...){ }}
      if(!written)try{unwritten(row);}catch(...){ }
      // The disk answers again and nothing waits any more: one row says how many went missing (held_record.hpp, stage 7).
      else try{
        Row gap{"hostAction",{},{}};uint64_t lost=0;
        {std::lock_guard lock(mutex_);if(rows_.empty())lost=lost_-toldLost_;}
        if(lost){
          gap.record="{\"time\":"+jsonQuote(hostLogTime())+",\"event\":\"hostAction\",\"values\":{\"action\":277,\"stage\":7,\"ok\":false,\"items\":"+std::to_string(lost)+"}}";
          if(write_(gap.record)){std::lock_guard lock(mutex_);toldLost_+=lost;}
        }
      }catch(...){ }
      --unwritten_;
    }
  }
  // Lock held.
  void forget(const Row& row){if(const auto found=last_.find(row.event);found!=last_.end()&&found->second==row.fields)last_.erase(found);}
  mutable std::mutex mutex_;std::condition_variable wake_;std::thread thread_;Write write_;
  std::deque<Row> rows_;std::map<std::string,std::string> last_;bool running_=false,ending_=false;uint64_t lost_=0,toldLost_=0;
  std::atomic<uint32_t> unwritten_{0};
};
// Never destroyed: threads that outlive the service's main function still leave rows.
inline HostLogWriter& hostLogWriter(){static auto& writer=*new HostLogWriter;return writer;}
inline bool writeHostLogRecord(const std::string& record){std::lock_guard lock(hostLogProcessMutex());return appendHostLogRecordLocked(record);}
// How long the end of the service waits for the rows it left: a disk that is only slow has written them by then, and Windows gives
// a service that stops with it little more.
inline constexpr uint32_t hostLogStopMs=3000;
// The writer runs for as long as this lives.
struct HostLogWriting {
  void start() noexcept {hostLogWriter().start(writeHostLogRecord);}
  ~HostLogWriting(){hostLogWriter().stop();}
};
// Fixed public diagnostics only; never accepts exception text or credentials.
// Journal errors cannot fail service control or a streaming transaction.
inline std::string hostLogEventFields(std::initializer_list<std::pair<const char*,int64_t>> values){
  std::string fields="{";for(const auto& [key,value]:values){if(!hostLogField(key)||value<0||value>4294967295LL)continue;if(fields.size()>1)fields+=',';fields+=jsonQuote(key)+':'+(hostLogBoolean(key)?std::string(value?"true":"false"):std::to_string(value));}return fields+'}';
}
inline void recordHostEvent(const char* event,std::initializer_list<std::pair<const char*,int64_t>> values,bool deduplicate=false) noexcept {
  try {
    if(!operationalLogEnabled)return;
    if(!hostLogEvent(event))return;
    HostLogWriter::Row row{event,hostLogEventFields(values),{}};
    if(hostLogWriter().leave(row,deduplicate)==HostLogWriter::Left::yours&&!writeHostLogRecord(row.record))hostLogWriter().unwritten(row);
  }catch(...){ }
}
// The newest records, at most 192 in 60,000 bytes: when they do not all fit,
// the oldest go. Host settings' log view does not show stream observations
// (observations=false), so a long stream's rows cannot push its events out.
inline std::string hostLogSnapshotOf(const std::vector<std::string>& lines,bool observations=true) {
  std::deque<std::string> records;
  for(const auto& line:lines) {
    if(line.size()>2048)continue;
    try{const auto value=JsonParser::parse(line);if(!observations&&value.get("event").string()=="streamObservation")continue;
      const auto record=safeHostLogRecord(value);if(!record.empty()){records.push_back(record);if(records.size()>192)records.pop_front();}}catch(...){ }
  }
  size_t size=2;for(const auto& row:records)size+=row.size()+1;
  while(size>60000&&!records.empty()){size-=records.front().size()+1;records.pop_front();}
  std::string result="[";for(const auto& row:records){if(result.size()>1)result+=',';result+=row;}return result+']';
}
inline std::string hostLogSnapshot(bool observations=true) {
  requireAdmin();std::vector<std::string> lines;
  const auto directory=machineDirectory();if(!trustedMachineFile(directory))return "[]";
  for(const auto* name:{L"events.previous.jsonl",L"events.jsonl"}) {
    const auto path=directory/name;if(!std::filesystem::exists(path))continue;
    if(!trustedMachineFile(path)||std::filesystem::file_size(path)>65536)continue;
    std::ifstream file(path,std::ios::binary);std::string line;
    while(std::getline(file,line))lines.push_back(line);
  }
  return hostLogSnapshotOf(lines,observations);
}
}
