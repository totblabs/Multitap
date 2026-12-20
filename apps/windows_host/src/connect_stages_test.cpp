// connect-timing-v1 (connect_stages.hpp): the stages a stream start reports,
// their stream.info member and their Host log fields.
#include "connect_stages.hpp"
#include "media_start_stages.hpp"
#include "operational_log.hpp"
#include <iostream>
#include <stdexcept>
using namespace host;
namespace {
void require(bool value, const char* reason) { if (!value) throw std::runtime_error(reason); }
using std::chrono::milliseconds;

void stagesFromOneClock() {
  ConnectStages stages;
  const auto t0 = ConnectStages::Clock::now();
  stages.received = t0; stages.admitted = t0 + milliseconds(3); stages.worker = t0 + milliseconds(143);
  stages.dispatched = t0 + milliseconds(363); stages.info = t0 + milliseconds(458); stages.frame = t0 + milliseconds(500);
  require(stages.admitMs() == 3u && stages.workerMs() == 140u && stages.displayMs() == 220u && stages.mediaMs() == 95u && stages.frameMs() == 42u, "Stage arithmetic is wrong");
  require(stages.json() == R"({"admitMs":3,"workerMs":140,"displayMs":220,"mediaMs":95})", "stream.info carries exactly the four service stages");
  // Independent outputs announce no stream.info: their first frame counts from the dispatch.
  stages.info.reset();
  require(stages.frameMs() == 137u && !stages.mediaMs() && stages.json() == R"({"admitMs":3,"workerMs":140,"displayMs":220})", "A missing end leaves its stage out");
  require(ConnectStages::logged(stages.mediaMs()) < 0 && ConnectStages::logged(stages.frameMs()) == 137, "A missing stage must be left out of the log record");
  ConnectStages late; late.received = t0 + milliseconds(10); late.admitted = t0;
  require(!late.admitMs(), "A reversed interval is not a stage");
  ConnectStages hung; hung.received = t0; hung.admitted = t0 + std::chrono::hours(2);
  require(hung.admitMs() == ConnectStages::maxMs, "A stage is capped at its maximum");
}

void startInfoMember() {
  ConnectStages stages; const auto t0 = ConnectStages::Clock::now();
  stages.received = t0; stages.admitted = t0 + milliseconds(1); stages.worker = t0 + milliseconds(2); stages.dispatched = t0 + milliseconds(4); stages.info = t0 + milliseconds(8);
  const std::string info = R"({"type":"stream.info","codec":"h264","width":1280,"height":720,"audio":{"sampleRate":48000,"channels":2,"format":"s16le","available":true},"sessionId":"s","epoch":1})";
  const auto out = withStartStages(std::vector<uint8_t>(info.begin(), info.end()), stages);
  const std::string text(out.begin(), out.end());
  const auto parsed = JsonParser::parse(text);
  require(parsed.get("type").string() == "stream.info" && parsed.get("width").number() == 1280 && parsed.get("audio").get("channels").number() == 2 && parsed.get("epoch").number() == 1, "The worker's own fields must stay");
  require(parsed.get("startStages").get("admitMs").number() == 1 && parsed.get("startStages").get("workerMs").number() == 1 && parsed.get("startStages").get("displayMs").number() == 2 && parsed.get("startStages").get("mediaMs").number() == 4, "startStages missing from the start's stream.info");
  require(text.rfind(info.substr(0, info.size() - 1), 0) == 0, "Only a last member is appended; nothing else is rewritten");
  const std::string spaced = "{\"type\":\"stream.info\"} \r\n";
  const auto trimmed = withStartStages({spaced.begin(), spaced.end()}, stages);
  require(JsonParser::parse(std::string(trimmed.begin(), trimmed.end())).get("startStages").get("mediaMs").number() == 4, "Trailing whitespace");
  const std::string empty = "{}";
  const auto filled = withStartStages({empty.begin(), empty.end()}, stages);
  require(JsonParser::parse(std::string(filled.begin(), filled.end())).get("startStages").get("admitMs").number() == 1, "An empty object gets no leading comma");
  for (const std::string other : {std::string("[1,2]"), std::string(""), std::string("{\"a\":1")}) {
    const auto unchanged = withStartStages({other.begin(), other.end()}, stages);
    require(std::string(unchanged.begin(), unchanged.end()) == other, "Anything but one object stays unchanged");
  }
}

void hostLogKeepsStages() {
  for (const char* name : {"admitMs", "workerMs", "displayMs", "displaySdkMs", "displaySettleMs", "displayRounds", "mediaMs", "frameMs"})
    require(hostLogField(name) && !hostLogBoolean(name), "A stage is not a Host log number");
  const auto record = safeHostLogRecord(JsonParser::parse(R"({"time":"2026-11-02T23:00:00.000Z","event":"hostAction","values":{"action":200,"ok":true,"stage":10,"error":0,"admitMs":3,"workerMs":140,"displayMs":220,"mediaMs":95,"frameMs":42,"secret":"x"}})"));
  const auto parsed = JsonParser::parse(record);
  require(parsed.get("values").get("workerMs").number() == 140 && parsed.get("values").get("frameMs").number() == 42 && parsed.get("values").get("stage").number() == 10, "The stage 10 record lost its stages");
  require(record.find("secret") == std::string::npos, "Only listed fields are kept");
}

// media_start_stages.hpp: the worker's own steps, its private packet and the service's reading of it.
void mediaStagesPacket() {
  MediaStartStages stages; stages.preMs = 4; stages.deviceMs = 1900; stages.captureMs = 120; stages.wgcMs = 0; stages.encoderMs = 60; stages.setupMs = 5; stages.audioMs = 20; stages.workerMs = 2110; stages.warm = 1;
  stages.capGdiMs = 2; stages.capDeviceMs = 3; stages.capItemMs = 70; stages.capPoolMs = 30; stages.capSessionMs = 4; stages.capStartMs = 9; stages.encoderOpenMs = 140; stages.early = 1; stages.capListMs = 6; stages.capHold = 2;
  const auto packet = mediaStartStagesPacket("s-1", stages);
  require(packet == R"({"type":"worker.media.stages","sessionId":"s-1","stages":{"preMs":4,"deviceMs":1900,"captureMs":120,"wgcMs":0,"encoderMs":60,"setupMs":5,"audioMs":20,"workerMs":2110,"warm":1,"capGdiMs":2,"capDeviceMs":3,"capItemMs":70,"capPoolMs":30,"capSessionMs":4,"capStartMs":9,"encoderOpenMs":140,"early":1,"capListMs":6,"capHold":2}})", "The packet's exact shape");
  const auto read = mediaStartStagesFrom(JsonParser::parse(packet), "s-1");
  require(read && read->deviceMs == 1900 && read->workerMs == 2110 && read->warm == 1 && read->preMs == 4 && read->setupMs == 5
    && read->capGdiMs == 2 && read->capDeviceMs == 3 && read->capItemMs == 70 && read->capPoolMs == 30 && read->capSessionMs == 4 && read->capStartMs == 9 && read->encoderOpenMs == 140 && read->early == 1 && read->capListMs == 6 && read->capHold == 2, "The service reads what the worker sent");
  require(!mediaStartStagesFrom(JsonParser::parse(packet), "s-2") && !mediaStartStagesFrom(JsonParser::parse(packet), ""), "Another session's packet is no record");
  const auto broken = [&](const std::string& from, const std::string& to) { auto text = packet; const auto at = text.find(from); require(at != std::string::npos, "test text"); text.replace(at, from.size(), to); return !mediaStartStagesFrom(JsonParser::parse(text), "s-1"); };
  require(broken("\"warm\":1", "\"warm\":5") && broken("\"preMs\":4", "\"preMs\":-1") && broken("\"preMs\":4", "\"preMs\":4.5") && broken("\"preMs\":4", "\"preMs\":\"4\"")
    && broken("\"deviceMs\":1900", "\"deviceMs\":600001") && broken(",\"warm\":1", "") && broken("\"warm\":1", "\"warm\":1,\"extra\":1")
    && broken("\"capHold\":2", "\"capHold\":3") && broken(",\"capHold\":2", "") && broken("\"early\":1", "\"early\":4") && broken(",\"early\":1", "") && broken("\"capItemMs\":70", "\"capItemMs\":600001") && broken("\"encoderOpenMs\":140", "\"encoderOpenMs\":1.5")
    && broken("worker.media.stages", "worker.media.stage") && broken("}}", "},\"x\":1}"), "Anything but the exact shape is no record");
  const auto limit = mediaStartStagesFrom(JsonParser::parse(R"({"type":"worker.media.stages","sessionId":"s-1","stages":{"preMs":600000,"deviceMs":0,"captureMs":0,"wgcMs":0,"encoderMs":0,"setupMs":0,"audioMs":0,"workerMs":0,"warm":0,"capGdiMs":0,"capDeviceMs":0,"capItemMs":0,"capPoolMs":0,"capSessionMs":0,"capStartMs":600000,"encoderOpenMs":0,"early":3,"capListMs":0,"capHold":0}})"), "s-1");
  require(limit && limit->preMs == resizeStageMaxMs && limit->warm == 0 && limit->capStartMs == resizeStageMaxMs && limit->early == earlyOpenMax, "The maximum is a value");
  // "warm" carries take()'s answer (media_warmup.hpp captureTake*): 0 to mediaStartWarmMax.
  for (uint32_t answer = 0; answer <= mediaStartWarmMax; ++answer) {
    auto text = packet; text.replace(text.find("\"warm\":1"), 8, "\"warm\":" + std::to_string(answer));
    const auto answered = mediaStartStagesFrom(JsonParser::parse(text), "s-1");
    require(answered && answered->warm == answer, "A take() answer is not read");
  }
  require(mediaStartWarmMax == 4, "The answers are 0 to 4");
  // The service's record: every field a Host log number; none without a packet.
  const std::optional<MediaStartStages> none, some = stages;
  const auto fields = mediaStartStageFields(stages);
  require(fields.size() == mediaStartStageCount && mediaStartStageCount == 19, "nineteen record fields");
  for (const auto& [name, value] : fields) require(hostLogField(name) && !hostLogBoolean(name), "A media stage is not a Host log number");
  require(fields[1].first == std::string("mediaDeviceMs") && fields[1].second == 1900 && fields[8].first == std::string("mediaWarm") && fields[8].second == 1
    && fields[11].first == std::string("mediaCapItemMs") && fields[11].second == 70 && fields[15].first == std::string("mediaEncoderOpenMs") && fields[15].second == 140 && fields[16].first == std::string("mediaEarly") && fields[16].second == 1
    && fields[17].first == std::string("mediaCapListMs") && fields[18].first == std::string("mediaCapHold"), "Record names and values");
  require(mediaStageLogged(none, &MediaStartStages::deviceMs) < 0 && mediaStageLogged(some, &MediaStartStages::deviceMs) == 1900 && mediaStageLogged(some, &MediaStartStages::wgcMs) == 0, "No packet leaves the fields out; a zero is kept");
  const auto record = safeHostLogRecord(JsonParser::parse(R"({"time":"2026-12-07T03:00:00.000Z","event":"hostAction","values":{"action":200,"ok":true,"stage":10,"error":0,"mediaMs":2200,"mediaPreMs":4,"mediaDeviceMs":1900,"mediaCaptureMs":120,"mediaWgcMs":0,"mediaEncoderMs":60,"mediaSetupMs":5,"mediaAudioMs":20,"mediaWorkerMs":2110,"mediaWarm":1,"mediaCapGdiMs":2,"mediaCapDeviceMs":3,"mediaCapItemMs":70,"mediaCapPoolMs":30,"mediaCapSessionMs":4,"mediaCapStartMs":9,"mediaEncoderOpenMs":140,"mediaEarly":1,"mediaCapListMs":6,"mediaCapHold":2}})"));
  const auto parsed = JsonParser::parse(record);
  require(parsed.get("values").get("mediaDeviceMs").number() == 1900 && parsed.get("values").get("mediaWarm").number() == 1 && parsed.get("values").get("mediaWorkerMs").number() == 2110
    && parsed.get("values").get("mediaCapItemMs").number() == 70 && parsed.get("values").get("mediaEncoderOpenMs").number() == 140 && parsed.get("values").get("mediaEarly").number() == 1
    && parsed.get("values").get("mediaCapListMs").number() == 6 && parsed.get("values").get("mediaCapHold").number() == 2, "The Host log keeps the media stages");
}
}  // namespace
int main() {
  try {
    stagesFromOneClock(); startInfoMember(); hostLogKeepsStages(); mediaStagesPacket();
    std::cout << "connect stages: 4 groups passed\n";
    return 0;
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
