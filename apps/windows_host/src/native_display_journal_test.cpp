#include "native_display_journal.hpp"
#include <iostream>
using namespace host;
namespace {
void require(bool value,const char* reason){if(!value)throw std::runtime_error(reason);}
NativeRuntimeRecord fixture(){return {"ROOT\\DISPLAY\\00a1","stable",7,{{"0",1600,900},{"1",1280,720}}};}
struct Memory {
  std::optional<std::string> bytes;bool fail=false;
  NativeRuntimeJournalAccess access(){return {[this]{return bytes;},[this](const auto& expected,const auto& desired){if(fail||expected!=bytes)return false;bytes=desired;return true;}};}
};
}
int main(){try{int passed=0,fileCases=0;
  {const auto record=fixture();const auto decoded=parseNativeRuntimeRecord(nativeRuntimeBytes(record));require(decoded.instance==record.instance&&decoded.generation==7&&decoded.outputs==record.outputs&&!decoded.uncertain(),"Journal roundtrip lost verified dimensions");++passed;}
  for(const auto phase:{"stable","stopped","starting","changing","recovery"}){auto record=fixture();record.phase=phase;const auto decoded=parseNativeRuntimeRecord(nativeRuntimeBytes(record));require(decoded.uncertain()==(record.phase!="stable"&&record.phase!="stopped"),"Interrupted runtime phase was treated as clean");++passed;}
  for(int scenario=0;scenario<18;++scenario){auto value=JsonParser::parse(nativeRuntimeBytes(fixture()));auto& fields=std::get<Json::Object>(value.value);switch(scenario){case 0:fields["schema"].value=3.0;break;case 1:fields["provider"].value=std::string("other");break;case 2:fields["deviceInstanceId"].value=std::string("ROOT\\OTHER\\00a1");break;case 3:fields["generation"].value=0.0;break;case 4:fields["generation"].value=1.5;break;case 5:fields["generation"].value=4294967296.0;break;case 6:fields["phase"].value=std::string("ready");break;case 7:fields["phase"].value=true;break;case 8:fields["extra"].value=true;break;case 9:fields["outputs"].value=Json::Array{};break;default:{auto& outputs=std::get<Json::Array>(fields["outputs"].value);auto& first=std::get<Json::Object>(outputs[0].value);switch(scenario){case 10:first["id"].value=std::string("1");break;case 11:first["width"].value=1599.0;break;case 12:first["height"].value=0.0;break;case 13:first["width"].value=4294967296.0;break;case 14:first["height"].value=3841.0;break;case 15:first["width"].value=std::string("1600");break;case 16:first["private"].value=true;break;case 17:outputs.push_back(outputs.back());break;}}}
    // Serialize malformed fixture values without the journal writer, whose
    // production validation would reject them before the parser is exercised.
    std::function<std::string(const Json&)> encode=[&](const Json& v)->std::string{if(const auto* o=std::get_if<Json::Object>(&v.value)){std::string out="{";for(const auto& [key,item]:*o){if(out.size()>1)out+=',';out+=jsonQuote(key)+':'+encode(item);}return out+'}';}if(const auto* a=std::get_if<Json::Array>(&v.value)){std::string out="[";for(const auto& item:*a){if(out.size()>1)out+=',';out+=encode(item);}return out+']';}if(const auto* s=std::get_if<std::string>(&v.value))return jsonQuote(*s);if(const auto* b=std::get_if<bool>(&v.value))return *b?"true":"false";if(const auto* n=std::get_if<double>(&v.value)){std::ostringstream out;out<<std::setprecision(16)<<*n;return out.str();}return "null";};bool rejected=false;try{(void)parseNativeRuntimeRecord(encode(value));}catch(...){rejected=true;}require(rejected,"Malformed journal admitted restart configuration");++passed;
  }
  {Memory memory;NativeRuntimeJournal journal(memory.access());require(!journal.load(fixture().instance),"Fresh journal fabricated prior completion");require(journal.store(fixture()),"Fresh journal could not save");NativeRuntimeJournal restarted(memory.access());const auto previous=restarted.load(fixture().instance);require(previous&&previous->outputs==fixture().outputs&&previous->generation==7,"Clean restart forgot committed viewport dimensions");auto old=fixture();old.generation=6;require(!restarted.store(old)&&parseNativeRuntimeRecord(*memory.bytes).generation==7,"Restart generation moved backwards");++passed;}
  {Memory memory;memory.bytes=nativeRuntimeBytes(fixture());NativeRuntimeJournal journal(memory.access());journal.load(fixture().instance);auto changing=fixture();changing.phase="changing";++changing.generation;require(journal.store(changing),"Write-ahead journal failed");NativeRuntimeJournal restarted(memory.access());require(restarted.load(fixture().instance)->uncertain(),"A new process forgot an interrupted viewport change");++passed;}
  {Memory memory;memory.bytes=nativeRuntimeBytes(fixture());NativeRuntimeJournal journal(memory.access());journal.load(fixture().instance);const auto before=memory.bytes;memory.fail=true;auto changing=fixture();changing.phase="changing";require(!journal.store(changing)&&memory.bytes==before&&journal.record()->phase=="stable","Failed journal write changed known committed state");++passed;}
  {Memory memory;memory.bytes=nativeRuntimeBytes(fixture());NativeRuntimeJournal journal(memory.access());journal.load(fixture().instance);auto foreign=fixture();foreign.generation=20;memory.bytes=nativeRuntimeBytes(foreign);require(!journal.store(fixture())&&parseNativeRuntimeRecord(*memory.bytes).generation==20,"Journal overwrote a concurrent writer");++passed;}
  {Memory memory;memory.bytes=nativeRuntimeBytes(fixture());NativeRuntimeJournal journal(memory.access());bool rejected=false;try{journal.load("ROOT\\DISPLAY\\00a2");}catch(...){rejected=true;}require(rejected,"Another installed device inherited the journal");++passed;}
  {Memory memory;memory.bytes=std::string(4097,'x');NativeRuntimeJournal journal(memory.access());bool rejected=false;try{journal.load(fixture().instance);}catch(...){rejected=true;}require(rejected,"Oversized runtime record was accepted");++passed;}
  {Memory memory;NativeRuntimeJournal journal(memory.access());journal.load(fixture().instance);auto other=fixture();other.instance="ROOT\\DISPLAY\\00a2";bool rejected=false;try{journal.load(other.instance);}catch(...){rejected=true;}require(rejected&&!journal.store(other)&&!memory.bytes,"Fresh missing record could switch the device binding");++passed;}
  {const auto old=R"({"schema":1,"provider":"libvirtualdisplay-1.6.4","deviceInstanceId":"ROOT\\DISPLAY\\00a1","generation":7,"phase":"stopped","outputs":[{"id":"0","width":1600,"height":900}]})";Memory memory;memory.bytes=old;NativeRuntimeJournal journal(memory.access());const auto previous=journal.load(fixture().instance);require(previous&&previous->baselineHash.empty()&&previous->outputs[0].width==1600,"Existing runtime schema lost committed dimensions");auto upgraded=*previous;upgraded.generation++;require(journal.store(upgraded)&&JsonParser::parse(*memory.bytes).get("schema").number()==2,"Existing runtime schema did not migrate through protected storage");++passed;}
  for(int scenario=0;scenario<3;++scenario){auto record=fixture();record.phase=scenario==2?"stable":"changing";record.baselineHash=scenario==0?std::string(63,'a'):scenario==1?std::string(64,'G'):std::string(64,'a');bool rejected=false;try{(void)nativeRuntimeBytes(record);}catch(...){rejected=true;}require(rejected,"Invalid or clean-phase recovery binding was accepted");++passed;}
  const auto root=std::filesystem::current_path()/L".artifacts"/(L"native-runtime-file-qa-"+temporarySuffix());std::filesystem::create_directories(root);const auto path=root/L"native-display-runtime.json";
  const auto trusted=[root](const std::filesystem::path& value){const auto full=std::filesystem::absolute(value).lexically_normal();const auto parent=full.parent_path();const DWORD attributes=GetFileAttributesW(full.c_str());return (full==root||parent==root)&&attributes!=INVALID_FILE_ATTRIBUTES&&!(attributes&FILE_ATTRIBUTE_REPARSE_POINT);};
  {NativeRuntimeJournal journal(nativeRuntimeFileAccess(path,trusted));require(!journal.load(fixture().instance)&&journal.store(fixture()),"Actual file journal create/flush/rename failed");NativeRuntimeJournal restarted(nativeRuntimeFileAccess(path,trusted));require(restarted.load(fixture().instance)->outputs==fixture().outputs,"Actual reopened file lost viewport dimensions");++passed;++fileCases;
    auto changing=fixture();changing.phase="changing";++changing.generation;require(restarted.store(changing),"Actual file journal atomic replacement failed");NativeRuntimeJournal interrupted(nativeRuntimeFileAccess(path,trusted));require(interrupted.load(fixture().instance)->uncertain(),"Actual reopened file forgot a pending change");++passed;++fileCases;
    const auto changed=nativeRuntimeBytes(changing);{std::ofstream file(path,std::ios::binary|std::ios::trunc);file<<"independent edit";}auto next=fixture();next.generation=9;require(!interrupted.store(next)&&readNativeRuntimeFile(path,trusted)==std::optional<std::string>("independent edit"),"Actual file replacement overwrote independent bytes");++passed;++fileCases;
    const auto refused=nativeRuntimeFileAccess(path,[](const auto&){return false;});bool denied=false;try{(void)refused.load();}catch(...){denied=true;}require(denied&&!refused.save(std::nullopt,changed),"Untrusted runtime path was read or replaced");++passed;++fileCases;
  }
  {
    // The group recovery history uses a 64-hex digest and .json. The
    // destination fits, but appending a second GUID to it can exceed MAX_PATH.
    auto dir = std::filesystem::current_path() / L".artifacts" / temporarySuffix();
    if (dir.native().size() < 175) dir += std::wstring(175 - dir.native().size(), L'q');
    require(std::filesystem::create_directories(dir), "Long journal directory collision");
    const auto history = dir / (std::wstring(64, L'a') + L".json");
    const auto sibling = dir / (std::wstring(64, L'b') + L".json");
    std::filesystem::path pending;
    bool allowTemp = true;
    const auto trust = [&](const std::filesystem::path& value) {
      const auto flags = GetFileAttributesW(value.c_str());
      if (flags == INVALID_FILE_ATTRIBUTES || (flags & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
      if (value == dir) return true;
      if (value.parent_path() != dir) return false;
      if (value == history || value == sibling) return true;
      pending = value;
      return allowTemp;
    };
    const auto journal = nativeJournalFileAccess(history,4096,[](const auto&){},trust);
    const auto other = nativeJournalFileAccess(sibling,4096,[](const auto&){},trust);
    require(journal.save(std::nullopt,"first") && journal.load() == "first" &&
            !pending.empty() && pending.native().size() < history.native().size(),
            "Long journal creation did not use a compact sibling"); ++passed; ++fileCases;
    const auto previous = pending;
    require(other.save(std::nullopt,"unrelated") && pending != previous &&
            journal.save("first","second") && journal.load() == "second" &&
            other.load() == "unrelated", "Long journal replacement affected another record"); ++passed; ++fileCases;
    pending.clear();
    allowTemp = false;
    require(!journal.save("second","rejected") && !pending.empty() && !std::filesystem::exists(pending) &&
            journal.load() == "second" && other.load() == "unrelated",
            "Refusing an untrusted temporary file did not preserve the original"); ++passed; ++fileCases;
    pending.clear();
    require(!journal.save("first","stale") && pending.empty() && journal.load() == "second",
            "A stale writer reached the temporary file"); ++passed; ++fileCases;
  }
  std::cout<<"{\"cases\":"<<passed<<",\"actualWorkspaceFileCases\":"<<fileCases<<",\"actualFileCreateFlushRename\":true,\"fileAclValidation\":\"substituted\",\"deviceCertificateRegistryChanges\":0,\"driverCalls\":0,\"crash\":\"journal reopen fixture; no power-loss test\"}\n";return 0;
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
