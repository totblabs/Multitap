#include "host_observation_log.hpp"
#include <atomic>
#include <chrono>
#include <iostream>
#include <set>
#include <thread>

namespace {
using host::Json;
const std::string session="12345678-1234-4234-8234-000000000001";
void require(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
Json snapshot(unsigned epoch=1,const std::string& id=session,bool tracks=false){
  return host::JsonParser::parse("{\"type\":\""+std::string(tracks?"stream.tracks.stats":"stream.stats")+"\",\"sessionId\":"+host::jsonQuote(id)+
    (tracks?",\"topologyEpoch\":":",\"epoch\":")+std::to_string(epoch)+R"(,"observability":{"protocol":"stream-observability-v1","metrics":{"hostQueuePackets":2,"hostQueueBytes":1024,"hostQueueOldestUs":3000,"serviceCpuPct10":10,"workerCpuPct10":50,"readbackUs":100,"readbackMaxUs":200,"password":"PRIVATE_SENTINEL","relayQueueBytes":999}}})");
}
// A stream start's stage row with every timing filled: about 600 bytes, so
// 192 of them pass the snapshot's 60,000 bytes. items carries the order.
std::string stageRow(unsigned order){
  std::string values="{\"ok\":true,\"action\":200,\"stage\":10,\"items\":"+std::to_string(order);
  for(const auto* key:{"admitMs","workerMs","displayMs","mediaMs","frameMs","mediaPreMs","mediaDeviceMs","mediaCaptureMs","mediaWgcMs","mediaEncoderMs","mediaSetupMs","mediaAudioMs","mediaWorkerMs","mediaCapGdiMs","mediaCapDeviceMs","mediaCapItemMs","mediaCapPoolMs","mediaCapSessionMs","mediaCapStartMs","mediaEncoderOpenMs","mediaCapListMs"})
    values+=",\""+std::string(key)+"\":4000000000";
  return "{\"time\":\"2026-12-18T10:00:00.000Z\",\"event\":\"hostAction\",\"values\":"+values+"}}";
}
// journal-thread-v1: the writer of the service's rows, on a disk of this test's own.
struct Disk {
  std::mutex mutex;std::condition_variable freed;std::vector<std::string> rows;bool stuck=false;int refusals=0,asked=0;
  bool write(const std::string& row){std::unique_lock lock(mutex);++asked;freed.wait(lock,[&]{return !stuck;});if(refusals>0){--refusals;return false;}rows.push_back(row);return true;}
  void hold(bool on){{std::lock_guard lock(mutex);stuck=on;}freed.notify_all();}
  template<class Done> bool until(Done done){for(int n=0;n<1000;++n){{std::lock_guard lock(mutex);if(done())return true;}std::this_thread::sleep_for(std::chrono::milliseconds(5));}return false;}
};
host::HostLogWriter::Row numbered(unsigned n,const char* event="hostAction"){return {event,"{\"action\":200,\"items\":"+std::to_string(n)+"}",{}};}
unsigned number(const std::string& row){return unsigned(host::JsonParser::parse(row).get("values").get("items").number());}
void writerCases(int& checks) {
  using Left=host::HostLogWriter::Left;
  {// Without its thread the caller writes, and a repeated row is told apart as before.
    host::HostLogWriter writer;auto row=numbered(1),again=numbered(1),changed=numbered(2);
    require(writer.leave(row,true)==Left::yours&&!host::safeHostLogRecord(host::JsonParser::parse(row.record)).empty(),"A row without a writer was not given back whole");
    require(writer.leave(again,true)==Left::repeated&&writer.leave(again,false)==Left::yours&&writer.leave(changed,true)==Left::yours,"A repeated row was not told apart");
    writer.unwritten(changed);require(writer.leave(changed,true)==Left::yours,"A row that was never written counted as said");++checks;}
  {// A disk that does not answer: whoever has a row goes on at once, and the rows arrive in order later.
    Disk disk;disk.hold(true);host::HostLogWriter writer;writer.start([&](const std::string& row){return disk.write(row);});
    const auto began=std::chrono::steady_clock::now();for(unsigned n=0;n<300;++n){auto row=numbered(n);require(writer.leave(row,false)==Left::taken,"The writer did not take a row");}
    require(std::chrono::steady_clock::now()-began<std::chrono::milliseconds(500),"Leaving rows waited for the disk");
    disk.hold(false);writer.stop();require(disk.rows.size()==300&&writer.lost()==0,"Rows were lost behind a slow disk");
    for(unsigned n=0;n<300;++n)require(number(disk.rows[n])==n,"Rows changed places");
    auto late=numbered(9);require(writer.leave(late,false)==Left::yours,"A writer that ended took a row");
    writer.start([&](const std::string& row){return disk.write(row);});require(writer.leave(late,false)==Left::taken,"The writer did not start again");writer.stop();require(number(disk.rows.back())==9,"The last row was not written at the end");++checks;}
  {// More than it keeps: the oldest go, the newest stay.
    Disk disk;disk.hold(true);host::HostLogWriter writer;writer.start([&](const std::string& row){return disk.write(row);});
    auto first=numbered(0);require(writer.leave(first,false)==Left::taken&&disk.until([&]{return disk.asked==1;}),"The first row did not reach the disk");
    for(unsigned n=1;n<=700;++n){auto row=numbered(n);(void)writer.leave(row,false);}
    require(!writer.written(30),"Rows that wait for the disk counted as written");
    disk.hold(false);require(writer.written(5000),"The backlog was never written");writer.stop();
    require(disk.rows.size()==host::HostLogWriter::most+2&&writer.lost()==700-host::HostLogWriter::most,"The backlog was not bounded");
    require(number(disk.rows.front())==0&&number(disk.rows[1])==701-host::HostLogWriter::most&&number(disk.rows[host::HostLogWriter::most])==700,"The newest rows did not stay");
    // The last row says what is missing, in a form the journal's readers take.
    const auto gap=host::JsonParser::parse(disk.rows.back());require(!host::safeHostLogRecord(gap).empty()&&gap.get("values").get("action").number()==277&&gap.get("values").get("stage").number()==7&&number(disk.rows.back())==700-host::HostLogWriter::most,"The rows that were lost were not told");++checks;}
  {// A state that was pushed out was never said: the same one is news again. One that stayed is not.
    Disk disk;disk.hold(true);host::HostLogWriter writer;writer.start([&](const std::string& row){return disk.write(row);});
    auto first=numbered(0),state=numbered(1,"displayObserved"),stays=numbered(2,"serviceState");require(writer.leave(first,false)==Left::taken&&disk.until([&]{return disk.asked==1;}),"The first row did not reach the disk");
    require(writer.leave(state,true)==Left::taken&&writer.leave(stays,true)==Left::taken,"The writer did not take a state");
    for(unsigned n=1;n<host::HostLogWriter::most;++n){auto row=numbered(n);(void)writer.leave(row,false);}
    auto again=numbered(1,"displayObserved"),known=numbered(2,"serviceState");require(writer.leave(known,true)==Left::repeated&&writer.leave(again,true)==Left::taken,"A state that never reached the journal counted as said");
    disk.hold(false);writer.stop();++checks;}
  {// The file is in use for a moment: tried again. For longer: given up, and the same row is news again.
    Disk disk;disk.refusals=2;host::HostLogWriter writer;writer.start([&](const std::string& row){return disk.write(row);});
    auto row=numbered(5,"displayObserved");require(writer.leave(row,true)==Left::taken&&disk.until([&]{return disk.rows.size()==1;}),"A row was given up too early");
    {std::lock_guard lock(disk.mutex);disk.refusals=host::HostLogWriter::tries;disk.asked=0;}
    auto next=numbered(6,"displayObserved");require(writer.leave(next,true)==Left::taken&&disk.until([&]{return disk.asked==host::HostLogWriter::tries;}),"A row that fails was not tried again");
    bool told=false;for(int n=0;n<400&&!told;++n){auto same=numbered(6,"displayObserved");told=writer.leave(same,true)==Left::taken;if(!told)std::this_thread::sleep_for(std::chrono::milliseconds(5));}
    writer.stop();require(told&&disk.rows.size()==3&&number(disk.rows[1])==6&&writer.lost()==1,"A row that was given up stayed said");
    require(number(disk.rows.back())==1&&writer.written(0),"The one row that was lost was not told");++checks;}
  {// Many threads while it ends: every row is written once, by the writer or by the one who has it.
    for(int round=0;round<20;++round){Disk disk;host::HostLogWriter writer;writer.start([&](const std::string& row){return disk.write(row);});
      std::mutex mutex;std::vector<unsigned> mine;std::vector<std::thread> threads;
      for(unsigned t=0;t<8;++t)threads.emplace_back([&,t]{for(unsigned n=0;n<50;++n){auto row=numbered(t*50+n);if(writer.leave(row,false)==Left::yours){std::lock_guard lock(mutex);mine.push_back(t*50+n);}}});
      std::this_thread::sleep_for(std::chrono::microseconds(100*round));writer.stop();for(auto& thread:threads)thread.join();
      std::multiset<unsigned> all(mine.begin(),mine.end());for(const auto& row:disk.rows)all.insert(number(row));
      require(all.size()==400&&std::set<unsigned>(all.begin(),all.end()).size()==400,"A row was lost or written twice at the end");}
    ++checks;}
}
std::vector<Json> drain(host::HostObservationLogBuffer& buffer){std::vector<Json> rows;while(buffer.pending())buffer.drain([&](const std::string& row){require(row.find("PRIVATE_SENTINEL")==std::string::npos,"Log retained private payload");rows.push_back(host::JsonParser::parse(row));});return rows;}
}
int main(){try{
  int checks=0;
  require(!host::operationalLogEnabled,"Fixture must never write installed Host journal");
  {host::queueHostObservationLog(host::streamObservationJson(snapshot()));require(!host::hostObservationLogsPending(),"OFF queued a real journal record");++checks;}
  {host::HostObservationLogBuffer buffer;buffer.observe(snapshot(),0);buffer.observe(snapshot(),29999);require(!buffer.pending(),"Snapshot logged before its batching interval");buffer.observe(snapshot(),30000);const auto rows=drain(buffer);require(rows.size()==2,"Service and worker sources were not split");
    for(const auto& row:rows){require(row.get("sessionId").string()==session&&row.get("epoch").number()==1&&row.get("windowMs").number()==30000&&row.get("samples").number()==3&&!row.get("final").boolean(),"Window metadata incorrect");
      const auto& values=row.get("values");require(std::holds_alternative<std::nullptr_t>(values.get("password").value)&&std::holds_alternative<std::nullptr_t>(values.get("relayQueueBytes").value),"Log accepted unallowlisted metrics");
      if(row.get("source").string()=="host-service")require(values.get("hostQueueBytes").number()==1024&&std::holds_alternative<std::nullptr_t>(values.get("workerCpuPct10").value),"Service record confused worker provenance");
      else require(values.get("workerCpuPct10").number()==50&&std::holds_alternative<std::nullptr_t>(values.get("serviceCpuPct10").value),"Worker record confused service provenance");}++checks;}
  {host::HostObservationLogBuffer buffer;buffer.observe(snapshot(),100);buffer.finish("other-session",500);require(!buffer.pending(),"Other session ended active diagnostics");buffer.finish(session,5100);const auto rows=drain(buffer);require(rows.size()==2&&rows.front().get("final").boolean()&&rows.front().get("windowMs").number()==5000,"Short disconnect lost final summary");buffer.finish(session,6000);require(!buffer.pending(),"Final summary was duplicated");++checks;}
  {host::HostObservationLogBuffer buffer;buffer.observe(snapshot(),0);buffer.observe(snapshot(2),1000);const auto first=drain(buffer);require(first.size()==2&&first.front().get("epoch").number()==1&&first.front().get("final").boolean(),"Resize relabeled previous epoch");buffer.finish(session,2000);const auto second=drain(buffer);require(second.size()==2&&second.front().get("epoch").number()==2,"Resize mixed observations across epochs");++checks;}
  {host::HostObservationLogBuffer buffer;buffer.observe(snapshot(7,session,true),100);buffer.finish(session,200);const auto rows=drain(buffer);require(rows.size()==2&&rows.front().get("topologyEpoch").number()==7&&std::holds_alternative<std::nullptr_t>(rows.front().get("epoch").value),"Track log invented shared output epoch");++checks;}
  {host::HostObservationLogBuffer buffer;buffer.observe(snapshot(1,"PRIVATE_SENTINEL"),0);buffer.finish("PRIVATE_SENTINEL",30001);require(!buffer.pending(),"Log accepted a non-UUID correlation string");auto bad=snapshot();std::get<Json::Object>(bad.value)["epoch"].value=-1.0;buffer.observe(bad,0);require(!buffer.pending(),"Log accepted invalid epoch");++checks;}
  {host::HostObservationLogBuffer buffer;for(unsigned n=0;n<40;++n)buffer.observe(snapshot(n),n*1000);buffer.finish(session,40000);require(buffer.dropped()>0,"Stalled writer did not bound diagnostic backlog");
    unsigned rows=0;while(buffer.pending()){unsigned batch=0;buffer.drain([&](const std::string& row){++batch;++rows;require(!host::safeHostLogRecord(host::JsonParser::parse(row)).empty(),"Staged row failed safe projection");});require(batch<=4,"Collector drain exceeded batch bound");}require(rows<=16,"Pending journal memory exceeded record bound");++checks;}
  {host::HostObservationLogBuffer buffer;buffer.observe(snapshot(),1000);buffer.observe(snapshot(),10);const auto rows=drain(buffer);require(rows.size()==2&&rows.front().get("windowMs").number()==0&&rows.front().get("final").boolean(),"Clock reset produced negative duration");++checks;}
  {host::HostObservationLogBuffer buffer;const std::string next="12345678-1234-4234-8234-000000000002";buffer.observe(snapshot(),0);buffer.finish(session,1);buffer.drain([&](const std::string&){buffer.observe(snapshot(2,next),2);throw std::runtime_error("injected disk sink failure");});buffer.finish(next,3);require(drain(buffer).size()==2,"Writer failure held producer lock or broke next session");++checks;}
  {host::HostObservationLogBuffer buffer;buffer.observe(snapshot(2),0);buffer.observe(snapshot(1),1);buffer.finish(session,2);buffer.observe(snapshot(3),3);const auto rows=drain(buffer);require(rows.size()==2&&rows.front().get("epoch").number()==2&&rows.front().get("samples").number()==1,"Late epoch or retired session polluted diagnostics");++checks;}
  {const auto source=host::JsonParser::parse(R"({"time":"2026-10-30T10:00:00.000Z","event":"displayObserved","values":{"reboot":true,"monitors":2,"password":"PRIVATE_SENTINEL"},"token":"PRIVATE_SENTINEL"})");const auto raw=host::safeHostLogRecord(source);require(raw==R"({"time":"2026-10-30T10:00:00.000Z","event":"displayObserved","values":{"monitors":2,"reboot":true}})","Legacy safe log shape changed");++checks;}
  // The snapshot keeps the newest rows when they do not all fit (Host
  // settings' log view, the diagnostic report and the encoder panel read it).
  {std::vector<std::string> lines;for(unsigned n=0;n<200;++n)lines.push_back(stageRow(n));
    lines.push_back(R"({"time":"2026-12-18T11:00:00.000Z","event":"serviceState","values":{"running":true}})");
    const auto text=host::hostLogSnapshotOf(lines);const auto rows=std::get<Json::Array>(host::JsonParser::parse(text).value);
    require(text.size()<=60000,"Snapshot passed its 60,000 bytes");
    require(rows.size()>=2&&rows.size()<192,"Fixture rows did not reach the byte bound");
    require(rows.back().get("event").string()=="serviceState","Snapshot cut the newest record");
    for(size_t i=0;i+1<rows.size();++i)require(rows[i].get("values").get("items").number()==double(200-(rows.size()-1)+i),"Snapshot is not the newest rows in order");
    ++checks;}
  // A long stream writes far more observation rows than 192; the log view,
  // which does not show them, still gets the events before them.
  {host::HostObservationLogBuffer buffer;buffer.observe(snapshot(),0);buffer.observe(snapshot(),30000);std::string observation;
    buffer.drain([&](const std::string& row){observation=row;});require(!host::safeHostLogRecord(host::JsonParser::parse(observation)).empty(),"Fixture observation row is not valid");
    std::vector<std::string> lines;for(unsigned n=0;n<20;++n)lines.push_back(stageRow(n));for(unsigned n=0;n<300;++n)lines.push_back(observation);
    const auto all=std::get<Json::Array>(host::JsonParser::parse(host::hostLogSnapshotOf(lines)).value);
    for(const auto& row:all)require(row.get("event").string()=="streamObservation","Fixture did not crowd the events out of the full snapshot");
    const auto shown=std::get<Json::Array>(host::JsonParser::parse(host::hostLogSnapshotOf(lines,false)).value);
    require(shown.size()==20,"Observation rows pushed events out of the log view");
    for(size_t i=0;i<shown.size();++i)require(shown[i].get("event").string()=="hostAction"&&shown[i].get("values").get("items").number()==double(i),"Log view rows are not the events in order");
    ++checks;}
  writerCases(checks);
  std::cout<<"Host observation log: "<<checks<<" cases passed; memory-only fixture, real journal disabled\n";return 0;
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
