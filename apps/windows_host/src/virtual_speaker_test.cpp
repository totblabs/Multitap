// virtual-speaker-v1 (virtual_speaker.hpp): a streamed desktop without a sound output device. When the sound thread asks Windows and
// what it tells the service, on a clock of the test's own; the service's plan with a substituted speaker, Windows and clock, one case
// for every way a stream can go; the thread that carries it out; the service's file; the record's number; the call sites. Then, read
// only, this machine's own outputs and a moment of its real sound capture. Nothing is plugged in, and no sound setting is touched.
#include "virtual_speaker.hpp"
#include "virtual_speaker_native.hpp"
#include "virtual_speaker_store.hpp"
#include "speaker_device.hpp"
#include "sound_device_fixture.hpp"
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <regex>

namespace {
using namespace host;
using namespace std::chrono_literals;
unsigned checks = 0;
void require(bool condition, const std::string& reason) { ++checks; if (!condition) throw std::runtime_error(reason); }
using Time = std::chrono::steady_clock::time_point;
const Time origin = Time{} + 1000h;

// --- The names and words ----------------------------------------------------------
void words() {
  require(virtualSpeakerCapabilityField(true) == ",\"virtualSpeakerProtocol\":\"virtual-speaker-v1\"" && virtualSpeakerCapabilityField(false).empty(), "the capability's text");
  require(usb::uac::vendor == virtualSpeakerVendor && usb::uac::product == virtualSpeakerProduct, "the speaker's identity");
  for (const auto* own : {LR"({2}.\\?\usb#vid_1209&pid_0003&mi_00#7&1f2e3d4c&0&0000#{6994ad04-93ef-11d0-a3cc-00a0c9223196}\global)", LR"({2}.\\?\USB#VID_1209&PID_0003#MULTITAP-SPEAKER#{6994ad04})", LR"(\\?\usb#vid_1209&pid_0003)"})
    require(virtualSpeakerPath(own), "the Host's speaker was not known");
  for (const auto* other : {L"", LR"({2}.\\?\hdaudio#func_01&ven_10ec&dev_0887#4&5b2c91b&0&0001#{6994ad04}\ertopo)", LR"({2}.\\?\usb#vid_1209&pid_0001&mi_00#7)", LR"({2}.\\?\usb#vid_1209&pid_00031&mi_00#7)", LR"({2}.\\?\usb#vid_046d&pid_0003&mi_00#7)", LR"({2}.\\?\root#vid_1209&pid_0003)"})
    require(!virtualSpeakerPath(other), "another device was taken for the Host's speaker");
  // The worker's message, there and back; nothing that is not exactly one is taken.
  for (const auto output : {Output::none, Output::stopped, Output::there, Output::own, Output::other}) for (const bool others : {false, true}) {
    const auto read = JsonParser::parse(speakerOutputMessage("a\"b", {output, others}));
    const auto look = speakerOutput(read);
    require(look && *look == OutputLook{output, others} && read.get("sessionId").string() == "a\"b", "the worker's message did not come back");
  }
  for (const auto* wrong : {"{}", R"({"type":"worker.speaker.output"})", R"({"type":"worker.speaker.output","output":"none"})", R"({"type":"worker.speaker.output","output":"none","others":1})", R"({"type":"worker.speaker.output","output":"","others":false})",
                            R"({"type":"worker.speaker.output","output":"NONE","others":false})", R"({"type":"worker.speaker.whose","output":"none","others":false})"})
    require(!speakerOutput(JsonParser::parse(wrong)), std::string("taken: ") + wrong);
  require(!speakerOutput(JsonParser::parse(speakerOutputMessage("a", {Output::unknown, false}))), "an answer that is not known was sent as one");
  const auto whose = JsonParser::parse(speakerWhoseMessage("s1"));
  require(whose.get("type").string() == speakerWhoseType && whose.get("sessionId").string() == "s1", "the service's word");
  SoundOutputs outputs;
  require(outputs.statsField().empty() && !outputs.whoseAsked(), "something was known before anything was asked");
  outputs.device(true); require(outputs.statsField() == ",\"soundDevice\":true", "soundDevice true");
  outputs.device(false); require(outputs.statsField() == ",\"soundDevice\":false", "soundDevice false");
  outputs.device(std::nullopt); require(outputs.statsField().empty(), "soundDevice while it is not known");
  outputs.whose(); require(outputs.whoseAsked(), "whose");
}

// --- The worker: when Windows is asked and what is told ----------------------------
struct Worker {
  using Capture = OutputWatch::Capture;
  OutputLook windows{Output::there, false}; bool service = false;       // `service`: it has to know whose the output is
  unsigned looks = 0, whoseLooks = 0; std::vector<OutputLook> told; SoundOutputs outputs;
  Time now = origin; std::optional<OutputWatch> watch;
  Worker() { begin(); }
  void begin() {
    watch.emplace(OutputWatch::Access{[this](bool whose) { ++looks; whoseLooks += whose; return windows; }, [this] { return service; },
                                      [this](const OutputLook& look) { told.push_back(look); if (look.now == Output::none) service = true; }, [this](std::optional<bool> there) { outputs.device(there); }, &outputs.seen()});
  }
  void go(std::chrono::milliseconds time, Capture capture) { for (const auto until = now + time; now < until; now += 10ms) watch->tick(now, capture); }
  std::string field() const { return outputs.statsField(); }
};
const std::string there = ",\"soundDevice\":true", missing = ",\"soundDevice\":false";
void worker() {
  using Capture = OutputWatch::Capture;
  // A device that stays, read at its own loopback: Windows is not asked once in ten minutes, and nobody is told anything.
  { Worker w; w.go(10min, Capture::endpoint); require(w.looks == 0 && w.told.empty() && w.field() == there, "a desktop whose device stays was asked about it"); }
  // Process loopback (a physical PC with its speakers muted) says nothing of a device: Windows is asked at its start, every two seconds
  // and at every change. Nobody is told anything of a device that stays.
  { Worker w; w.go(10min, Capture::process); require(w.looks <= 300 && w.whoseLooks == 0 && w.told.empty() && w.field() == there, "process loopback with a device");
    w.go(1s, Capture::process); const unsigned looks = w.looks; w.watch->changed(); w.go(10ms, Capture::process); require(w.looks == looks + 1 && w.told.empty(), "a change"); }
  // The PC F1 as it was recorded on 2027-01-01 (Host 1.1.122). 05:24:53 and 05:49:45: process loopback started, and there was no device
  // from the beginning. Nothing changes and nothing fails there; only Windows' answer says it.
  { Worker w; w.windows = {Output::none, false}; w.go(290ms, Capture::process); require(w.told.empty(), "F1 without a device: too early"); w.go(20ms, Capture::process); require(w.told == std::vector{OutputLook{Output::none, false}} && w.field() == missing, "F1 without a device from the start was not told within 310 ms"); w.go(10min, Capture::process); require(w.told.size() == 1, "told again"); }
  // 05:11:08 and 05:14:02: ten changes within 100 ms, a device that is there for 1.0 and 2.1 s, and then none. With Windows' word of its
  // going, and without.
  for (const auto stays : {1000ms, 2100ms}) for (const bool word : {true, false}) {
    Worker w; w.windows = {Output::none, false}; w.go(150ms, Capture::process);
    for (int i = 0; i < 10; ++i) { w.windows.now = i % 2 ? Output::there : Output::none; w.watch->changed(); w.go(10ms, i % 3 ? Capture::none : Capture::process); }
    w.go(stays, Capture::process); require(w.told.empty() && w.field() == there, "F1's device of a second or two was missing");
    w.windows.now = Output::none; if (word) w.watch->changed(); w.go(word ? 1510ms : 3510ms, Capture::process);
    require(w.told == std::vector{OutputLook{Output::none, false}} && w.field() == missing, "F1's device went, and nobody was told" + std::string(word ? "" : " without Windows' word of it"));
    // And it comes and goes again: the service hears each.
    w.windows.now = Output::there; w.watch->changed(); w.go(stays, Capture::process); w.windows.now = Output::none; w.watch->changed(); w.go(1510ms, Capture::process); require(w.told.size() == 3 && w.told.back().now == Output::none, "the watching ended with a device that was seen");
  }
  // The default device changes: the capture is away for a moment, and so may Windows' answer be. No need.
  { Worker w; w.go(5s, Capture::endpoint); w.watch->changed(); w.windows.now = Output::none; w.go(1490ms, Capture::none);
    require(w.told.empty() && w.field() == there, "a device that was away for a second and a half was missing"); w.windows.now = Output::there; w.go(200ms, Capture::none); w.go(5s, Capture::endpoint);
    require(w.told.empty() && w.field() == there, "a changed device was told"); }
  // Twice, 200 ms each: they do not add up.
  { Worker w; for (int i = 0; i < 2; ++i) { w.windows.now = Output::none; w.watch->changed(); w.go(200ms, Capture::none); w.windows.now = Output::there; w.watch->changed(); w.go(50ms, Capture::none); } require(w.told.empty(), "two short holes were one missing device"); }
  // The same where only Windows' answer said that there was one, and over a resize: it is the stream that had a device, not one run of its
  // capture. And without a word of Windows that the device went (Capture::none: the capture could not be opened).
  { Worker w; w.go(1s, Capture::endpoint); w.watch.reset(); w.begin(); w.windows.now = Output::none; w.go(1490ms, Capture::none); require(w.told.empty(), "a resize forgot that there was a device"); w.go(30ms, Capture::none); require(w.told.size() == 1, "a device that went for good was not told"); }
  { Worker w; w.go(3s, Capture::none); w.windows.now = Output::none; w.go(3600ms, Capture::none); require(w.told == std::vector{OutputLook{Output::none, false}}, "a device that was never captured went unnoticed"); }
  // None: told once after 300 ms, and the stream says so. Windows is asked seldom from then on.
  { Worker w; w.windows = {Output::none, false}; w.go(290ms, Capture::none); require(w.told.empty() && w.field().empty(), "told too early"); w.go(50ms, Capture::none);
    require(w.told == std::vector{OutputLook{Output::none, false}} && w.field() == missing, "a missing device was not told within 350 ms");
    const unsigned looks = w.looks; w.go(1min, Capture::none); require(w.told.size() == 1 && w.looks - looks <= 31, "told again, or asked without a pause");
    // The Host's speaker comes and is the default one; then a device of the user's own beside it, and as the default one.
    w.windows = {Output::own, false}; w.watch->changed(); w.go(20ms, Capture::none); require(w.told.back() == OutputLook{Output::own, false} && w.whoseLooks > 0 && w.field().empty(), "the speaker's arrival was not told, or the stream was sure of it before it was read");
    w.go(20ms, Capture::endpoint); require(w.field() == there, "the speaker is heard, and the stream does not say so");
    w.windows.others = true; w.go(11s, Capture::endpoint); require(w.told.back() == OutputLook{Output::own, true}, "another device beside the speaker was not seen within ten seconds");
    w.windows.now = Output::other; w.watch->changed(); w.go(20ms, Capture::endpoint); require(w.told.back() == OutputLook{Output::other, true} && w.told.size() == 4, "the user's own device as the default one was not told"); }
  // F1, process loopback: the television's sound goes 1.7 s after the start.
  { Worker w; w.go(1700ms, Capture::process); require(w.told.empty() && w.looks == 1, "there"); w.windows.now = Output::none; w.watch->changed(); w.go(1490ms, Capture::process); require(w.told.empty(), "too early"); w.go(20ms, Capture::process);
    require(w.told == std::vector{OutputLook{Output::none, false}} && w.field() == missing, "a device that went under process loopback was not told"); }
  // Windows' sound service does not run: said as that, and nothing is known of a device. It is no need (the plan). Started later, and
  // no device there: a need 1.5 s after Windows first says so, however long it was silent before.
  { Worker w; w.windows.now = Output::stopped; w.go(1s, Capture::none); require(w.told == std::vector{OutputLook{Output::stopped, false}} && w.field().empty() && !w.service, "a sound service that does not run");
    w.go(1min, Capture::none); w.windows.now = Output::unknown; w.watch->changed(); w.go(1s, Capture::none); w.windows.now = Output::none; w.watch->changed(); w.go(1490ms, Capture::none); require(w.told.size() == 1 && w.field().empty(), "a service that only started was a desktop without a device"); w.go(50ms, Capture::none); require(w.told.size() == 2 && w.told.back().now == Output::none && w.field() == missing, "no device after the service's start"); }
  { Worker w; w.windows.now = Output::stopped; w.go(1min, Capture::process); w.windows.now = Output::none; w.watch->changed(); w.go(1490ms, Capture::process); require(w.told.size() == 1, "the silence of the stopped service counted"); w.go(50ms, Capture::process); require(w.told.size() == 2, "a need after the service's start"); }
  // Windows gives the same answer with a stopped service as without a device (seen on Windows Server): only the running one's counts.
  { const auto notFound = HRESULT_FROM_WIN32(ERROR_NOT_FOUND); require(uint32_t(notFound) == 0x80070490, "the answer's number");
    require(noOutputAnswer(notFound, SERVICE_RUNNING) == Output::none && noOutputAnswer(notFound, SERVICE_STOPPED) == Output::stopped, "no default output");
    for (const uint32_t state : {0u, uint32_t(SERVICE_START_PENDING), uint32_t(SERVICE_STOP_PENDING), uint32_t(SERVICE_PAUSED), uint32_t(SERVICE_PAUSE_PENDING), uint32_t(SERVICE_CONTINUE_PENDING)}) require(noOutputAnswer(notFound, state) == Output::unknown, "a service that does not run knew of its devices: " + std::to_string(state));
    for (const auto other : {E_FAIL, S_OK, RPC_E_CHANGED_MODE}) require(noOutputAnswer(other, SERVICE_RUNNING) == Output::unknown, "another failure was the answer that there is none"); }
  { Worker w; w.windows.now = Output::unknown; w.go(1min, Capture::none); require(w.told.empty() && w.field().empty() && w.looks <= 31, "no answer was taken for one"); w.go(1min, Capture::process); require(w.field().empty(), "not known"); w.go(1s, Capture::endpoint); require(w.field() == there, "a capture of the device is the answer"); }
  // No answer in the middle of a missing one: the time begins anew, and is the longer one.
  { Worker w; w.windows.now = Output::none; w.go(200ms, Capture::none); w.windows.now = Output::unknown; w.watch->changed(); w.go(20ms, Capture::none); w.windows.now = Output::none; w.watch->changed(); w.go(1490ms, Capture::none); require(w.told.empty(), "no answer counted as a missing device"); w.go(50ms, Capture::none); require(w.told.size() == 1, "missing"); }
  // Windows never says whose the default device is: told as that at once, and as another device after ten looks; not before.
  { Worker w; w.service = true; w.go(4400ms, Capture::endpoint); require(w.told == std::vector{OutputLook{Output::there, false}}, "a device that nothing is known of was somebody's too early"); w.go(300ms, Capture::endpoint); require(w.told.size() == 2 && w.told[1] == OutputLook{Output::other, true}, "a device that Windows never names is nobody's for good");
    w.watch->changed(); w.go(20ms, Capture::endpoint); require(w.told.back() == OutputLook{Output::there, false}, "a new device began with the old one's looks"); w.windows = {Output::own, false}; w.go(600ms, Capture::endpoint); require(w.told.back() == OutputLook{Output::own, false}, "Windows' own word came later"); }
  // A stream that has the speaker from its start: whose the output is, at once and whatever is captured.
  { Worker w; w.service = true; w.windows = {Output::other, true}; w.go(20ms, Capture::endpoint); require(w.told == std::vector{OutputLook{Output::other, true}}, "the first look"); w.go(1min, Capture::endpoint); require(w.told.size() == 1 && w.looks <= 8, "asked too often"); }
  // The service's word comes while the capture runs already.
  { Worker w; w.go(1s, Capture::endpoint); w.service = true; w.windows = {Output::own, false}; w.go(20ms, Capture::endpoint); require(w.told == std::vector{OutputLook{Output::own, false}}, "the service's word was not followed"); }
  // A resize: the sound thread ends and begins anew. Not known in between, and the service hears it again.
  { Worker w; w.service = true; w.windows = {Output::own, false}; w.go(1s, Capture::endpoint); w.watch.reset(); require(w.field().empty(), "known without a capture"); w.begin(); w.go(20ms, Capture::endpoint); require(w.told.size() == 2 && w.field() == there, "after a resize"); }
  // Whatever throws stays here.
  { OutputWatch watch({[](bool) -> OutputLook { throw std::runtime_error("x"); }, {}, {}, {}}); for (int i = 0; i < 100; ++i) watch.tick(origin + i * 1s, Capture::none); OutputWatch empty({}); empty.tick(origin, Capture::endpoint); empty.changed(); }
}

// --- The service's plan: one desktop, its real sound device, the speaker and the worker ---------------
using Stage = SpeakerStage; using Fault = SpeakerFault; using Why = SpeakerWhy;
struct Desktop {
  SpeakerPlan plan; Time now = origin;
  // Windows and the speaker. `arrival`: how long after the plug Windows has it; `defaults`: it makes it an output.
  bool possible = true, takes = true, defaults = true, sound = true; uint32_t failure = 0; std::chrono::milliseconds arrival{800};
  bool process = false;                                                 // the capture is process loopback, which runs in any case
  bool real = false, realDefault = true;                                // the user's own device, and whether Windows prefers it
  std::optional<Time> due;                                              // when the plan wants to be asked again
  std::optional<Time> plugAt; bool lost = false; unsigned plugs = 0, unplugs = 0;
  std::vector<SpeakerRow> rows; std::vector<bool> saved;
  // The worker of the running stream.
  std::string id; std::optional<OutputWatch> watch; std::atomic<bool> seen{false}; bool whose = false, names = true; unsigned told = 0;   // names: Windows says whose a device is

  explicit Desktop(bool needed = false, bool supported = true) : plan(needed, supported) {}
  bool has() const { return plugAt && !lost && !failure && now >= *plugAt + arrival; }
  OutputLook windows(bool asked) const {
    if (!sound) return {Output::stopped, false};
    const bool mine = has() && defaults;
    if (!real && !mine) return {Output::none, false};
    if (!asked) return {Output::there, false};
    if (!names) return {Output::there, false};
    return {mine && !(real && realDefault) ? Output::own : Output::other, real};
  }
  void begin(const std::string& session, bool audio = true, bool asked = true) {
    id = session; seen = false; whose = plan.begin(now, id, audio, asked); pass();
    if (audio) listen();
  }
  void listen() {
    watch.emplace(OutputWatch::Access{[this](bool asked) { return windows(asked); }, [this] { return whose; },
                                      [this](const OutputLook& look) { ++told; if (look.now == Output::none) whose = true; const auto read = speakerOutput(JsonParser::parse(speakerOutputMessage(id, look))); require(read.has_value(), "the worker's message"); plan.output(now, id, *read); pass(); }, {}, &seen});
  }
  void resize() { watch.reset(); now += 300ms; listen(); }
  void end() { watch.reset(); plan.end(now, id); id.clear(); whose = false; pass(); }
  // VirtualSpeaker::run, one turn after the other until nothing is left to do.
  void pass() {
    for (int i = 0; i < 20; ++i) {
      if (plan.in()) plan.seen(now, {plugAt && !lost && !failure, has(), plugAt ? failure : 0});
      const auto work = plan.work(now);
      if (work == SpeakerPlan::Work::plug && !plan.told() && !sound) plan.dropped();
      else if (work == SpeakerPlan::Work::plug) { const bool taken = possible && takes; if (possible) ++plugs; if (taken) { plugAt = now; lost = false; } plan.plugged(now, possible, taken); }
      else if (work == SpeakerPlan::Work::unplug) { ++unplugs; plugAt.reset(); plan.unplugged(now); }
      for (const auto& row : plan.takeRows()) rows.push_back(row);
      if (const auto memory = plan.takeMemory()) saved.push_back(*memory);
      if (work == SpeakerPlan::Work::none) { due = plan.wake(now); return; }
    }
    require(false, "the plan never comes to rest");
  }
  // The clock. A pass happens only when the plan asked for it, as on the real thread; the capture is the endpoint's own.
  void go(std::chrono::milliseconds time) {
    bool had = windows(false).now != Output::none;
    for (const auto until = now + time; now < until;) {
      now += 10ms;
      const bool has_ = windows(false).now != Output::none;
      if (watch) { if (has_ != had) watch->changed(); watch->tick(now, process ? OutputWatch::Capture::process : has_ && sound ? OutputWatch::Capture::endpoint : OutputWatch::Capture::none); }
      had = has_;
      if (due && now >= *due) pass();
    }
  }
  void device(bool present, bool preferred = true) { real = present; realDefault = preferred; if (watch) watch->changed(); }
  bool in() const { return plugAt.has_value(); }
  size_t count(Stage stage) const { return size_t(std::count_if(rows.begin(), rows.end(), [&](const auto& row) { return row.stage == stage; })); }
};
void plans() {
  // A device that stays: nothing is plugged in, written or remembered, over thirty streams.
  { Desktop d; d.real = true; for (int i = 0; i < 30; ++i) { d.begin("s" + std::to_string(i)); require(!d.whose, "asked whose"); d.go(3s); d.resize(); d.go(2s); d.end(); d.go(3s); } require(!d.plugs && d.rows.empty() && d.saved.empty() && !d.told, "a desktop whose device stays was touched"); }
  // None: plugged in once, heard, gone two seconds after the stream, and remembered.
  { Desktop d; d.begin("a"); require(!d.in(), "plugged in before anything was missing"); d.go(400ms); require(d.in() && d.plugs == 1, "a missing device brought no speaker within 400 ms");
    d.go(10s); require(d.rows.size() == 1 && d.rows[0].stage == Stage::heard && d.rows[0].cause == uint32_t(Why::missing) && d.rows[0].ok && d.rows[0].readyMs >= 800 && d.rows[0].readyMs <= 1200, "heard");
    require(d.saved == std::vector{true}, "not remembered"); d.go(20min); require(d.plugs == 1 && !d.unplugs && d.rows.size() == 1, "something happened in a stream that is heard");
    d.end(); require(d.in(), "gone at once: a stream that follows has to wait for it again"); d.go(1900ms); require(d.in(), "gone before the hand-over's end"); d.go(200ms); require(!d.in() && d.unplugs == 1, "left plugged in after the stream");
    require(d.rows.size() == 2 && d.rows[1].stage == Stage::unplugged && d.rows[1].active && !d.rows[1].changed && d.rows[1].runSeconds >= 1210 && d.rows[1].runSeconds <= 1214, "the end's record"); d.go(1h); require(d.plugs == 1 && d.rows.size() == 2, "something after the end");
    // The next one has it from its first moment, and is asked whose the output is.
    d.begin("b"); require(d.whose && d.in() && d.plugs == 2, "a remembered desktop had no speaker at its start"); d.go(5s); require(d.rows.back().stage == Stage::heard && d.rows.back().cause == uint32_t(Why::remembered), "why"); d.end(); d.go(3s); require(!d.in() && d.saved.size() == 1, "the second end"); }
  // F1: its television's sound is there at every start and goes with its picture 1.7 s later. Remembered, and not forgotten by the start
  // that has the device; the second connection has the speaker before its own device goes.
  { Desktop d; d.real = true; d.begin("a"); d.go(1700ms); require(!d.in(), "too early"); d.device(false); d.go(1400ms); require(!d.in(), "a device that may come back was replaced"); d.go(200ms); require(d.in(), "F1's first connection"); d.go(900ms); require(d.count(Stage::heard) == 1, "heard within three seconds"); d.go(10min); d.end(); d.go(3s); d.device(true);
    d.begin("b"); require(d.in(), "F1's second connection waits for it"); d.go(1700ms); d.device(false); d.go(20ms); require(d.windows(true).now == Output::own, "a hole between the two devices"); d.go(10min); d.end(); d.go(3s);
    require(d.plan.needed() && d.saved == std::vector{true} && d.count(Stage::failed) == 0 && d.count(Stage::heard) == 2 && !d.in(), "F1 was forgotten, or failed"); }
  // The same PC as its records have it: process loopback, no device from the start on, or one that comes and is gone after 1.0 or 2.1 s.
  for (const auto stays : {0ms, 1000ms, 2100ms}) { Desktop d; d.process = true; d.begin("a"); d.go(200ms); if (stays > 0ms) { for (int i = 0; i < 10; ++i) { d.device(i % 2); d.go(10ms); } require(d.real, "there"); d.go(stays); require(!d.in(), "a speaker beside a device"); d.device(false); }
    d.go(3s); require(d.in() && d.plugs == 1 && d.count(Stage::heard) == 1 && d.plan.needed(), "F1 stays silent, " + std::to_string(stays.count()) + " ms");
    // Its own device again for two seconds, and gone: the speaker is still there.
    d.device(true); d.go(2s); d.device(false); d.go(20ms); require(d.in() && d.plugs == 1 && d.windows(true).now == Output::own, "the speaker left for a device of two seconds"); d.go(10min); d.end(); d.go(3s);
    d.begin("b"); require(d.in() && d.whose, "the next stream has it from the start"); d.go(5s); require(d.count(Stage::heard) == 2, "heard again"); d.end(); d.go(3s); require(!d.in(), "left"); }
  // Two streams within a second: the speaker stays, one stream takes it from the other. Ten of them in a row.
  { Desktop d; d.begin("a"); d.go(5s); for (int i = 0; i < 10; ++i) { d.end(); d.go(500ms); require(d.in(), "gone in between"); d.begin("b" + std::to_string(i)); d.go(700ms); } d.go(2s); require(d.plugs == 1 && !d.unplugs, "plugged in again for a stream that followed at once"); require(d.count(Stage::heard) == 11, "a taken over speaker is heard as well"); d.end(); d.go(3s); require(d.unplugs == 1, "the last end"); }
  // A stream replaces another that never said its end.
  { Desktop d; d.begin("a"); d.go(5s); d.watch.reset(); d.begin("b"); d.go(5s); require(d.plugs == 1 && d.in(), "replaced"); d.plan.end(d.now, "a"); d.pass(); require(d.in() && d.plan.work(d.now) == SpeakerPlan::Work::none, "the old stream's late end took the new one's speaker"); d.end(); d.go(3s); require(!d.in(), "end"); }
  // Without sound: nothing, also where it is remembered; and one that is still there from the stream before goes at once.
  { Desktop d(true); d.begin("a", false); d.go(1min); require(!d.plugs && !d.whose, "a stream without sound got a speaker"); d.end(); d.go(1s); d.begin("b"); require(d.in(), "b"); d.go(2s); d.end(); d.go(500ms); d.begin("c", false); require(!d.in(), "a stream without sound kept the speaker"); d.end(); require(d.saved.empty(), "remembered anew"); }
  // A resize, ten times: the same stream. Neither unplugged nor tried a second time.
  { Desktop d; d.begin("a"); d.go(5s); for (int i = 0; i < 10; ++i) { d.resize(); d.go(1s); } require(d.plugs == 1 && !d.unplugs && d.rows.size() == 1, "a resize unplugged it or counted as a second try");
    // Also where the speaker did not work out: one record, no second try, for the whole stream.
    Desktop e; e.failure = 21; e.begin("a"); e.go(5s); for (int i = 0; i < 10; ++i) { e.resize(); e.go(1s); } require(e.plugs == 1 && e.rows.size() == 1 && e.rows[0].stage == Stage::failed && e.rows[0].cause == uint32_t(Fault::attach) && e.rows[0].error == 21 && !e.rows[0].ok && !e.in(), "a failed attach"); e.end(); e.go(1min); require(e.rows.size() == 1, "a record after a failure");
    e.failure = 0; e.begin("b"); e.go(5s); require(e.plugs == 2 && e.rows.back().stage == Stage::heard, "the next stream did not try again"); }
  // The user plugs a headset in meanwhile: theirs is the default one, the speaker stays until the end. That stream keeps the memory; a
  // next one of a minute with the headset there all the time drops it, and the one after that has no speaker.
  { Desktop d; d.begin("a"); d.go(1min); d.device(true); d.go(5min); require(d.in(), "unplugged under the stream"); d.end(); d.go(3s); require(d.plan.needed(), "forgotten by a stream that needed it");
    d.begin("b"); d.go(59s); d.end(); d.go(3s); require(d.plan.needed(), "forgotten after less than a minute"); d.begin("c"); d.go(61s); d.end(); require(!d.in() && !d.plan.needed() && d.saved == std::vector{true, false}, "not forgotten"); require(d.rows.back().stage == Stage::unplugged && d.rows.back().changed, "the record of it");
    const auto plugs = d.plugs; d.begin("d"); d.go(2min); d.end(); d.go(3s); require(d.plugs == plugs && !d.whose, "a forgotten desktop got the speaker");
    // And the headset goes: needed again.
    d.begin("e"); d.go(5s); d.device(false); d.go(2s); require(d.in() && d.saved.back(), "needed again"); d.end(); d.go(3s); }
  // The headset is pulled out again in the same stream: the speaker is still there. Nothing is forgotten, however long that stream was.
  { Desktop d(true); d.real = true; d.begin("a"); d.go(3min); d.device(false); d.go(3min); d.device(true); d.go(30min); d.end(); d.go(3s); require(d.plan.needed() && d.plugs == 1, "forgotten though the device went away meanwhile"); }
  // The headset goes as the next stream begins, before the thread has unplugged the speaker that was just forgotten: that one is taken
  // over, and the desktop needs it after all. Neither the memory nor the record of its end says that it was forgotten.
  { Desktop d(true); d.real = true; d.begin("a"); d.go(2min); d.watch.reset(); d.plan.end(d.now, "a"); require(d.plan.in() && !d.plan.needed(), "forgotten, and still plugged in"); require(!d.plan.begin(d.now, "b", true), "a forgotten speaker was asked for");
    d.plan.output(d.now, "b", {Output::none, false}); require(d.plan.work(d.now) == SpeakerPlan::Work::none && d.plan.needed(), "the speaker that was still there was not taken over"); d.pass(); require(d.saved == std::vector{true} && !d.unplugs, "a take-over was not remembered");
    d.plan.end(d.now, "b"); d.now += 3s; d.pass(); require(d.unplugs == 1 && d.rows.back().stage == Stage::unplugged && !d.rows.back().changed, "the record calls a speaker forgotten that is needed"); }
  // Another device beside the speaker that is not the default one counts as well: it is there.
  { Desktop d(true); d.real = true; d.realDefault = false; d.begin("a"); d.go(2min); d.end(); d.go(3s); require(!d.plan.needed(), "a device that is not the default one"); }
  // A device that Windows never names: whose the output is stays open for five seconds, then it counts as another one, and the memory goes.
  { Desktop d(true); d.real = true; d.names = false; d.begin("a"); d.go(3s); d.end(); d.go(3s); require(d.plan.needed(), "forgotten by a device that nothing was known of"); d.begin("b"); d.go(2min); d.end(); d.go(3s); require(!d.plan.needed() && !d.in(), "remembered for good because Windows does not name the device"); }
  // A worker that cannot be told (the display manager v1): nothing is plugged in from memory, which nobody would hear of or forget. Its own
  // word of a missing device counts as ever.
  { Desktop d(true); d.real = true; d.begin("a", true, false); d.go(2min); require(!d.plugs && !d.whose && d.rows.empty() && !d.told, "a remembered speaker for a worker that cannot be told"); d.end(); d.go(3s); d.real = false; d.begin("b", true, false); d.go(3s); require(d.plugs == 1 && d.rows.back().stage == Stage::heard && d.rows.back().cause == uint32_t(Why::missing), "its own word"); d.end(); d.go(3s); require(!d.in(), "end"); }
  // A Windows that cannot have the speaker (a Windows Server) has no record of it either, stream after stream.
  for (const bool sound : {true, false}) { Desktop d(false, false); d.possible = false; d.sound = sound; for (int i = 0; i < 3; ++i) { d.begin("s" + std::to_string(i)); d.go(10s); d.end(); d.go(3s); } require(d.told >= 3 && !d.plugs && d.rows.empty() && d.saved.empty(), "a Windows that cannot have the speaker wrote of it"); }
  // A stream that gets no first look (its worker ended before) proves nothing.
  { Desktop d(true); d.begin("a"); d.watch.reset(); d.go(10min); d.end(); d.go(3s); require(d.plan.needed() && !d.in(), "forgotten without a look"); }
  // The stream before forgot it, and the one that follows at once needs it after all: first with the thread between the two, then with
  // the worker's word in the middle of the unplug. The file says the last of it.
  { Desktop d(true); d.real = true; d.begin("a"); d.go(2min); d.end(); require(!d.in() && d.saved == std::vector{false}, "forgotten"); d.begin("b"); d.device(false); d.go(2s); require(d.in() && d.plan.needed() && d.saved == std::vector{false, true}, "needed after all"); d.end(); d.go(3s); require(!d.in(), "end"); }
  { Desktop d(true); d.real = true; d.begin("a"); d.go(2min); d.watch.reset(); d.plan.end(d.now, "a"); d.whose = d.plan.begin(d.now, "b", true); require(!d.whose && d.plan.work(d.now) == SpeakerPlan::Work::unplug, "a forgotten speaker stays"); d.id = "b"; d.real = false;
    d.plan.output(d.now, "b", {Output::none, false}); d.plugAt.reset(); ++d.unplugs; d.plan.unplugged(d.now); d.pass(); require(d.in() && d.plugs == 2 && d.plan.needed() && d.saved == std::vector{true}, "needed in the middle of the unplug"); d.whose = true; d.listen(); d.go(2s); require(d.rows.back().stage == Stage::heard, "heard"); d.end(); d.go(3s); require(!d.in(), "end"); }
  // What can go wrong, each one record and the silence of before.
  { Desktop d; d.takes = false; d.begin("a"); d.go(10min); require(d.plugs == 1 && d.rows.size() == 1 && d.rows[0].cause == uint32_t(Fault::refused) && d.rows[0].stage == Stage::failed, "refused"); d.end(); }
  { Desktop d; d.arrival = 24h; d.begin("a"); d.go(119s); require(d.rows.empty(), "given up too early"); d.go(3s); require(d.rows.size() == 1 && d.rows[0].cause == uint32_t(Fault::late) && !d.in() && d.rows[0].readyMs >= 120000, "late"); d.go(1h); require(d.plugs == 1, "a second try"); }
  { Desktop d; d.defaults = false; d.begin("a"); d.go(30s); require(d.rows.empty() && d.in(), "silent too early"); d.go(5s); require(d.rows.size() == 1 && d.rows[0].cause == uint32_t(Fault::silent) && !d.in(), "silent"); d.go(1h); require(d.plugs == 1, "a second try"); }
  { Desktop d; d.begin("a"); d.go(1min); d.lost = true; d.pass(); require(d.rows.size() == 2 && d.rows[1].cause == uint32_t(Fault::gone) && !d.in(), "gone"); d.go(1h); require(d.plugs == 1, "a second try"); }
  { Desktop d; d.possible = false; d.begin("a"); d.go(1h); require(!d.plugs && d.rows.size() == 1 && d.rows[0].stage == Stage::impossible && d.rows[0].cause == uint32_t(SpeakerBar::driver) && !d.rows[0].ok && d.saved.empty(), "no controller"); d.end(); d.go(1s); d.begin("b"); d.go(1s); require(d.rows.size() == 2, "said once a stream"); }
  // Windows' sound service does not run: no speaker, and the record says which of the two it was. When it runs, and there is no device: a need.
  { Desktop d(true); d.sound = false; d.begin("a"); d.go(1min); require(!d.plugs && d.rows.size() == 1 && d.rows[0].cause == uint32_t(SpeakerBar::service) && d.plan.needed(), "remembered, and the service does not run"); d.sound = true; d.go(5s); require(d.plugs == 1 && d.rows.back().stage == Stage::heard && d.rows.back().cause == uint32_t(Why::missing), "remembered, and the service runs later"); d.end(); d.go(3s); require(!d.in(), "end"); }
  // It was asked while the service started, and the worker has the answer by the time that comes back: the wish stays.
  { SpeakerPlan plan(true); (void)plan.begin(origin, "a", true); require(plan.work(origin) == SpeakerPlan::Work::plug && !plan.told(), "the wish"); plan.output(origin, "a", {Output::none, false}); plan.dropped(); require(plan.told() && plan.work(origin) == SpeakerPlan::Work::plug, "a wish that the worker confirmed was dropped"); }
  { Desktop d; d.sound = false; d.begin("a"); d.go(1h); d.resize(); d.go(1s); require(!d.plugs && d.rows.size() == 1 && d.rows[0].stage == Stage::impossible && d.rows[0].cause == uint32_t(SpeakerBar::service) && d.saved.empty(), "a stopped sound service"); d.sound = true; d.go(5s); require(d.in() && d.rows.back().stage == Stage::heard, "the service was started later"); }
  // A speaker that fails while it only waits for the next stream is no failure of a stream.
  { Desktop d; d.begin("a"); d.go(5s); d.end(); d.lost = true; d.pass(); require(!d.in() && d.count(Stage::failed) == 0, "a failure without a stream"); }
  // Thirty connections: as many ends as plugs, and no record but one of each.
  { Desktop d; for (int i = 0; i < 30; ++i) { d.begin("s" + std::to_string(i)); d.go(4s); d.end(); d.go(4s); require(!d.in(), "left plugged in"); } require(d.plugs == 30 && d.unplugs == 30 && d.count(Stage::heard) == 30 && d.count(Stage::unplugged) == 30 && d.rows.size() == 60 && d.saved.size() == 1, "thirty rounds"); }
  // Someone else's words: another stream's, a late one's.
  { Desktop d; d.begin("a"); d.plan.output(d.now, "b", {Output::none, false}); d.pass(); require(!d.in(), "another stream's word"); d.end(); d.plan.output(d.now, "a", {Output::none, false}); d.pass(); require(!d.in() && d.rows.empty(), "a word after the end"); }
}

// --- The thread -------------------------------------------------------------------
template<class F> bool soon(F&& condition, std::chrono::milliseconds limit = 10000ms) { for (const auto until = std::chrono::steady_clock::now() + limit; std::chrono::steady_clock::now() < until; std::this_thread::sleep_for(2ms)) if (condition()) return true; return condition(); }
struct Speaker {
  std::atomic<bool> in{false}, holdUnplug{false}, holdPlug{false}, needed{false}, runs{true}; std::atomic<unsigned> plugs{0}, unplugs{0}, holding{0}, records{0}, saves{0}, asked{0}, early{0};
  std::mutex mutex; std::optional<SpeakerRow> gone;                      // the last record of an end
  std::optional<SpeakerLost> lost() { std::lock_guard lock(mutex); require(gone.has_value(), "no record of its end"); return gone->lost; }
  void gate(std::atomic<bool>& hold) { ++holding; while (hold) std::this_thread::sleep_for(1ms); --holding; }
  VirtualSpeaker::Access access() {
    return {[this] { return runs.load(); }, [] { return true; }, [this] { gate(holdPlug); ++plugs; in = true; return true; }, [this] { gate(holdUnplug); ++unplugs; in = false; }, [this] { return SpeakerSeen{in, in, 0}; },
            [this] { return needed.load(); }, [this](bool value) { needed = value; ++saves; }, [this](const SpeakerRow& row) { if (row.stage == Stage::unplugged) { std::lock_guard lock(mutex); gone = row; } ++records; }, {},
            [this] { ++asked; if (in) ++early; return SpeakerLost{3, 570, 240}; }};
  }
};
// `act` in a thread: whether it came back while the device was held.
template<class F> bool returns(F act) { auto done = std::async(std::launch::async, act); const bool back = done.wait_for(5s) == std::future_status::ready; if (!back) std::cerr << "a caller waits for the device\n"; return back; }
void threads() {
  // Nobody needs it: no thread, no file, no question.
  { Speaker s; VirtualSpeaker speaker(s.access()); for (int i = 0; i < 30; ++i) { require(!speaker.begin("a", true), "whose"); speaker.output("a", {Output::there, false}); speaker.end("a"); } require(!speaker.threaded() && !s.plugs && !s.saves && !s.records, "a thread without a need"); }
  { Speaker s; VirtualSpeaker speaker(s.access()); (void)speaker.begin("a", true); speaker.output("a", {Output::none, false}); require(soon([&] { return s.in.load(); }), "plugged in"); speaker.output("a", {Output::own, false}); require(soon([&] { return s.records == 1; }) && s.needed, "heard and remembered");
    const auto ended = std::chrono::steady_clock::now(); speaker.end("a"); require(soon([&] { return !s.in; }) && std::chrono::steady_clock::now() - ended >= 1900ms, "unplugged after the hand-over"); require(soon([&] { return s.records == 2; }) && s.plugs == 1 && s.unplugs == 1 && s.saves == 1, "one of each");
    require(s.lost() == SpeakerLost{3, 570, 240} && s.asked == 1 && !s.early, "what was lost is not in the record of its end, or was asked before the end"); }
  // Not known is not nothing: no question set, or no answer to it.
  for (const bool set : {false, true}) { Speaker s; s.needed = true; auto access = s.access(); if (set) access.lost = []() -> SpeakerLost { throw std::runtime_error("x"); }; else access.lost = {}; VirtualSpeaker speaker(access); (void)speaker.begin("a", true); require(soon([&] { return s.in.load(); }), "in"); speaker.stop(); require(!s.lost(), "a number that nobody knows was written"); }
  // No caller waits for a slow device: not while it is plugged in, not while it is unplugged. A stream that begins while the speaker of
  // the one before goes gets its own.
  { Speaker s; s.needed = true; VirtualSpeaker speaker(s.access()); s.holdPlug = true; require(returns([&] { (void)speaker.begin("a", true); }), "begin waited for the plug"); require(soon([&] { return s.holding == 1; }), "plugging");
    require(returns([&] { speaker.output("a", {Output::none, false}); speaker.end("a"); (void)speaker.begin("b", true); }), "a caller waited for the plug"); s.holdPlug = false; require(soon([&] { return s.in.load(); }) && s.plugs == 1, "plugged in for b");
    s.holdUnplug = true; speaker.end("b"); require(soon([&] { return s.holding == 1; }), "unplugging"); require(returns([&] { (void)speaker.begin("c", true); speaker.output("c", {Output::none, false}); }), "a caller waited for the unplug"); s.holdUnplug = false;
    require(soon([&] { return s.plugs == 2 && s.in; }), "c got no speaker"); speaker.end("c"); }
  // The service stops: gone when stop() returns, in the middle of a stream, of the hand-over, and of the plug; and nothing comes after.
  for (int when = 0; when < 3; ++when) {
    Speaker s; s.needed = true; VirtualSpeaker speaker(s.access()); if (when == 2) s.holdPlug = true; (void)speaker.begin("a", true);
    if (when == 2) { require(soon([&] { return s.holding == 1; }), "plugging"); std::thread open([&] { std::this_thread::sleep_for(50ms); s.holdPlug = false; }); speaker.stop(); open.join(); }
    else { require(soon([&] { return s.in.load(); }), "in"); if (when == 1) speaker.end("a"); const auto at = std::chrono::steady_clock::now(); speaker.stop(); require(std::chrono::steady_clock::now() - at < 1500ms, "stop() waited for the hand-over"); }
    require(!s.in && s.plugs == s.unplugs && s.plugs == 1 && !speaker.in(), "the speaker stayed after the service's stop"); require(s.lost() == SpeakerLost{3, 570, 240} && !s.early, "the service's stop does not say what was lost"); speaker.end("a"); require(!speaker.begin("b", true), "a stream after the stop"); speaker.output("b", {Output::none, false}); std::this_thread::sleep_for(20ms); require(s.plugs == 1, "plugged in after the stop");
  }
  // A remembered desktop whose sound service does not run: nothing is plugged in until the worker says that there is no device.
  { Speaker s; s.needed = true; s.runs = false; VirtualSpeaker speaker(s.access()); require(speaker.begin("a", true), "remembered"); std::this_thread::sleep_for(50ms); require(!s.plugs, "plugged in with a stopped sound service"); speaker.output("a", {Output::none, false}); require(soon([&] { return s.in.load(); }) && s.plugs == 1, "the worker's word"); }
  // The worker's word that the sound service does not run is no need, whatever the service finds itself: no plug, and its row is written at
  // once, not when something else first needs the thread.
  { Speaker s; VirtualSpeaker speaker(s.access()); (void)speaker.begin("a", true); speaker.output("a", {Output::stopped, false}); require(soon([&] { return s.records == 1; }, 3000ms), "the row of a stopped sound service was not written"); std::this_thread::sleep_for(50ms); speaker.end("a"); speaker.stop(); require(!s.plugs && !s.saves && s.records == 1, "a stopped sound service was a need"); }
  // Destroyed without a stop: the same.
  { Speaker s; s.needed = true; { VirtualSpeaker speaker(s.access()); (void)speaker.begin("a", true); require(soon([&] { return s.in.load(); }), "in"); } require(!s.in, "left by the destructor"); }
  // The stream's hold: every way out of its thread, also an exception, ends it; without the service's speaker it does nothing.
  { Speaker s; s.needed = true; { const SpeakerStream none("x", true, true); require(!none.whose(), "no speaker of a service"); } VirtualSpeaker speaker(s.access()); serviceVirtualSpeaker() = &speaker;
    try { const SpeakerStream stream("a", true, true); require(stream.whose() && soon([&] { return s.in.load(); }), "the stream's hold"); throw std::runtime_error("worker crashed"); } catch (const std::runtime_error& error) { require(std::string(error.what()) == "worker crashed", error.what()); }
    require(soon([&] { return !s.in; }), "left after a crash"); { const SpeakerStream older("b", true, false); require(!older.whose(), "a worker that cannot be told was to be told"); } serviceVirtualSpeaker() = nullptr; }
  // Nothing is written on a Windows that cannot have it.
  { Speaker s; auto access = s.access(); access.possible = [] { return false; }; access.supported = [] { return false; }; VirtualSpeaker speaker(access); (void)speaker.begin("a", true); speaker.output("a", {Output::stopped, false}); speaker.output("a", {Output::none, false}); speaker.end("a"); std::this_thread::sleep_for(50ms); speaker.stop(); require(!s.records && !s.plugs, "records on a Windows that cannot have it"); }
  // Many at once, for the locks: streams, words and a stop from several threads.
  { Speaker s; VirtualSpeaker speaker(s.access()); std::vector<std::thread> all; for (int t = 0; t < 4; ++t) all.emplace_back([&, t] { const auto id = std::string(1, char('a' + t)); for (int i = 0; i < 2000; ++i) { (void)speaker.begin(id, i % 3 != 0); speaker.output(id, {i % 2 ? Output::none : Output::own, false}); if (i % 5) speaker.end(id); } }); for (auto& one : all) one.join(); speaker.stop(); require(!s.in && s.plugs == s.unplugs, "plugs and unplugs: " + std::to_string(s.plugs) + " " + std::to_string(s.unplugs)); }
  // The real device's own thread, with a substituted controller that refuses: each stream asks it once, and waits for the end of its own
  // try, not for the one before. One plug() attaches twice: a USB session that ends stops every attach of the machine, so the device tries
  // once more by itself (speaker_device.hpp plugIn).
  { Speaker s; s.needed = true; std::atomic<unsigned> tries{0}, rows{0}, error{0}; std::atomic<bool> hold{false}; usb::SpeakerDevice::Options options;
    options.driver.platformSupported = options.driver.packagePresent = options.driver.packageVerified = options.driver.protect = options.driver.protectionProven = [] { return true; }; options.driver.controllerState = [] { return 1; }; options.driver.install = [](bool&) { return DWORD(5); }; options.driver.detachAll = [] { return 0; };
    options.attach = [&](const std::string&, uint16_t, const std::string&) { ++tries; while (hold) std::this_thread::sleep_for(1ms); return 0; }; options.detach = [](int) { return true; };
    usb::SpeakerDevice device(options); auto access = s.access(); access.possible = [&] { return device.possible(); }; access.plug = [&] { return device.plug(); }; access.unplug = [&] { device.unplug(); }; access.seen = [&] { return speakerSeen(device); }; require(speakerLost(device) == SpeakerLost{}, "a speaker that never played lost something");
    access.record = [&](const SpeakerRow& row) { error = row.stage == Stage::failed && row.cause == uint32_t(Fault::attach) ? row.error : 999; ++rows; };
    VirtualSpeaker speaker(access); (void)speaker.begin("a", true); require(soon([&] { return rows == 1; }) && error == usb::speakerAttachFailed && tries == 2, "a refused plug"); const unsigned each = tries; std::this_thread::sleep_for(600ms); require(tries == each && !speaker.in(), "tried again in the same stream"); speaker.end("a");
    hold = true; (void)speaker.begin("b", true); require(soon([&] { return tries == each + 1; }), "the next stream did not try"); std::this_thread::sleep_for(600ms); require(rows == 1, "the next stream was given up for the failure of the one before"); hold = false; require(soon([&] { return rows == 2; }) && tries == each * 2, "the second failure"); speaker.end("b"); }
  // What the device or the file throws stays there.
  { VirtualSpeaker speaker({[]() -> bool { throw std::runtime_error("x"); }, []() -> bool { throw std::runtime_error("x"); }, [] { return true; }, [] { throw std::runtime_error("x"); }, {}, []() -> bool { throw std::runtime_error("x"); }, [](bool) { throw std::runtime_error("x"); }, [](const SpeakerRow&) { throw std::runtime_error("x"); }}); (void)speaker.begin("a", true); speaker.output("a", {Output::none, false}); std::this_thread::sleep_for(20ms); speaker.end("a"); }
}

// --- The service's file --------------------------------------------------------------
void store() {
  require(speakerNeededBytes(true) == "{\"needed\":true}" && speakerNeededBytes(false) == "{\"needed\":false}", "the two lines changed");
  require(speakerNeededPath().filename() == L"virtual-speaker.json" && speakerNeededPath().parent_path().filename() == L"private", "the file's place");
  const auto root = std::filesystem::current_path() / L".artifacts" / (L"virtual-speaker-qa-" + temporarySuffix()), folder = root / L"private", path = folder / L"virtual-speaker.json";
  struct Remove { std::filesystem::path path; ~Remove() { std::error_code ignored; std::filesystem::remove_all(path, ignored); } } remove{root};
  std::filesystem::create_directories(folder);
  const auto plant = [&](const std::string& bytes) { std::ofstream file(path, std::ios::binary | std::ios::trunc); file << bytes; };
  const auto saves = [&](bool needed) { try { saveSpeakerNeededFile(path, needed); return true; } catch (...) { return false; } };
  // A folder that anybody can write to is not the Host's: nothing in it is believed, nothing is written there.
  require(!loadSpeakerNeededFile(path), "a missing file");
  plant(speakerNeededBytes(true)); require(!loadSpeakerNeededFile(path), "a planted file was the Host's own"); require(!saves(false), "written into a folder that is not private");
  std::filesystem::remove(path);
  const bool administrator = elevated();
  if (administrator) {
    secureDirectory(folder, false);
    for (int i = 0; i < 2; ++i) { require(saves(true) && loadSpeakerNeededFile(path), "the Host's own file"); require(saves(false) && !loadSpeakerNeededFile(path), "not needed"); }
  }
  std::cout << "{\"kind\":\"virtual-speaker-store\",\"administrator\":" << (administrator ? "true" : "false") << "}\n";
}

// --- The sources: the record's number, and where the parts are called ----------------
std::string code(const std::filesystem::path& path) {
  std::ifstream file(path); std::string line, text;
  while (std::getline(file, line)) { const auto at = line.find("//"); text += (at == std::string::npos ? line : line.substr(0, at)) + '\n'; }
  return text;
}
size_t count(const std::string& text, const std::string& needle) { size_t n = 0; for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) ++n; return n; }
void sources() {
  const std::filesystem::path folder(MULTITAP_HOST_SOURCES);
  // Nobody else writes a hostAction 313: no constant, no record with the bare number.
  const std::regex constant(R"([Aa]ction\w*\s*=\s*313\b)"), record(R"("action"\s*,\s*(u?int\d+_t\()?313\b)"); unsigned constants = 0, files = 0;
  for (const auto& entry : std::filesystem::directory_iterator(folder)) {
    const auto extension = entry.path().extension(); if (extension != L".hpp" && extension != L".cpp") continue;
    const auto text = code(entry.path()); ++files; if (entry.path().filename() == L"virtual_speaker_test.cpp") continue;
    constants += unsigned(std::distance(std::sregex_iterator(text.begin(), text.end(), constant), std::sregex_iterator())); require(!std::regex_search(text, record), "a bare hostAction 313");
  }
  require(files > 100 && constants == 1, "hostAction 313 has " + std::to_string(constants) + " names in " + std::to_string(files) + " files");
  const auto agent = code(folder / L"agent.hpp"), service = code(folder / L"service.hpp"), media = code(folder / L"media.cpp"), native = code(folder / L"virtual_speaker_native.cpp");
  // Both sound threads hand their watch to the capture, each with its stream's own id, and only the session worker has one.
  require(count(agent, "if (local_) outputs.emplace(soundOutputAccess(session));") == 1 && count(agent, "if(local_)outputs.emplace(soundOutputAccess(session));") == 1 && count(agent, "outputs ? &*outputs : nullptr, &line)") == 1 && count(agent, "outputs?&*outputs:nullptr)") == 1, "a sound thread without its watch");
  // soundDevice: once, in the picture's own stats, for a stream that asked for sound. The stats of several pictures are checked exactly by released servers.
  require(count(agent, "soundOutputs_.statsField()") == 1 && count(agent, "if (audioRequested) stats << soundOutputs_.statsField();") == 1, "soundDevice");
  // A process capture is named as one: that it opened says nothing of a device.
  require(count(media, "outputs->tick(Clock::now(), !impl.ready ? OutputWatch::Capture::none : impl.process ? OutputWatch::Capture::process : OutputWatch::Capture::endpoint);") == 1 && count(media, "outputs->changed();") == 1, "the capture's loop");
  // The stream's hold is the first thing of its thread, so its last; the word to the worker goes before the start, never to a v1 worker.
  const auto thread = service.find("workerQuiescent_=false;worker_ = std::thread("), hold = service.find("const SpeakerStream speakerStream("), exit = service.find("}udpExit{udpTracks_.load()};");
  require(thread != std::string::npos && hold > thread && hold < exit && count(service, "const SpeakerStream speakerStream(") == 1, "the stream's hold");
  const auto starts = service.find("const auto commandText = lockedStart?"), whose = service.find("if(speakerStream.whose()){const auto whose=speakerWhoseMessage(id_);requireWorker(pipePacket(pipe,true,");
  require(whose != std::string::npos && whose < starts && service.find("request.get(\"audio\").boolean(true),v2);", hold) < hold + 200 && count(service, "speakerWhoseMessage(") == 1, "the word to the worker comes too late for its first look, or a v1 worker gets it");
  require(count(service, "==speakerWhoseType){if(streamSession.empty()||command.get(\"sessionId\").string()==streamSession)worker.speakerWhose();continue;}") == 1, "the worker drops the word that comes before its start");
  require(count(service, "==speakerOutputType){") == 1 && count(service, "speaker->output(id_,*look);return ControlAction::handled;}") == 1, "the worker's word leaves the Host or is lost");
  require(count(service, "==speakerWhoseType){") == 1 && service.find("==speakerWhoseType){") < service.find("worker.localControl(jsonObject(command));"), "the worker does not take the word");
  // Both ends of the service: after the streams are gone, before the USB parts.
  require(count(service, "endSpeaker();") == 2 && count(service, "bridge.reset();usb::servicePointerDevice()=nullptr;pointerDevice.reset();usb::serviceGamepads()=nullptr;gamepads.reset();endSpeaker();") == 2, "an end of the service keeps the speaker");
  require(count(service, "virtualSpeakerCapabilityField(") == 1, "the capability");
  const auto replaced = service.find("takeSettingsRequest()){if(speakerDevice)speakerDevice->reconsider();"); require(replaced != std::string::npos && replaced < service.find("requested=serviceConfigurationChanges.takeCapabilitiesRequest()"), "a replaced USB controller stays refused, or is reported before that is known");
  // What was lost, in fields that servers since before this record take (host-diagnostics.mjs drops a name it does not know), and only where it is known.
  require(count(service, "if(row.lost)recordHostEvent(") == 1 && count(service, "{\"items\",int64_t(row.lost->gaps)},{\"dropped\",int64_t(row.lost->ms)},{\"stale\",int64_t(row.lost->ownMs)}") == 1 && count(service, "[&device]{return speakerLost(device);}") == 1, "the record of what was lost");
  // Only Windows' own "there is none" is a need, and its sound service is asked, never touched.
  require(native.find("Output::none") == std::string::npos && count(native, "noOutputAnswer(found, soundServiceState())") == 1, "an answer that is none was made one");
  require(count(native, "SERVICE_QUERY_STATUS)") == 1 && count(native, "SC_MANAGER_CONNECT)") == 1 && count(native, "OpenServiceW(") == 1 && native.find("StartService") == std::string::npos && native.find("ControlService") == std::string::npos && native.find("ChangeServiceConfig") == std::string::npos, "the sound service is changed");
}

// --- The worker's whole way, over substituted devices (sound_device_fixture.hpp): the real capture's loop and the real question ----
void wholeWay() {
  const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  struct Uninit { HRESULT com; ~Uninit() { if (SUCCEEDED(com)) CoUninitialize(); } } uninit{com};
  soundfixture::Devices sound;
  // A machine whose own sound service does not run (a Windows Server) says that, and nothing of its devices.
  const bool running = soundServiceState() == SERVICE_RUNNING; const auto silent = running ? Output::none : Output::stopped; const std::string silence = running ? missing : "";
  require(running || soundServiceState() == SERVICE_STOPPED, "this machine's sound service is on its way"); require(soundOutputNow(false).now == silent, "Windows' answer that there is none was not taken for one");
  sound.state->device = true;
  require(soundOutputNow(false) == OutputLook{Output::there, false} && soundOutputNow(true) == OutputLook{Output::there, false}, "a device of which Windows does not say what it is was somebody's");
  sound.state->device = false;
  std::mutex mutex; std::vector<OutputLook> told; SoundOutputs outputs; std::atomic<unsigned> looks{0}, packets{0};
  const auto last = [&] { std::lock_guard lock(mutex); return told.empty() ? OutputLook{} : told.back(); };
  const auto run = [&](auto&& during) {
    std::atomic<bool> stop{false};
    std::thread stream([&] { const HRESULT own = CoInitializeEx(nullptr, COINIT_MULTITHREADED); { OutputWatch watch({[&](bool whose) { ++looks; return soundOutputNow(whose); }, [&] { return outputs.whoseAsked(); }, [&](const OutputLook& look) { if (look.now == Output::none) outputs.whose(); std::lock_guard lock(mutex); told.push_back(look); }, [&](std::optional<bool> there_) { outputs.device(there_); }});
      Loopback loopback; loopback.run(stop, std::chrono::steady_clock::now(), [&](std::vector<uint8_t>) { ++packets; }, nullptr, nullptr, {}, &watch); } if (SUCCEEDED(own)) CoUninitialize(); });
    try { during(); } catch (...) { stop = true; stream.join(); throw; }
    stop = true; stream.join();
  };
  // A device that stays: the capture says it, and Windows is never asked for it.
  sound.state->device = true;
  run([&] { require(soon([&] { return packets >= 20; }) && outputs.statsField() == there, "the device was not captured"); }); require(!looks && told.empty(), "a device that stays was asked about");
  // Process loopback runs without a device as well, and a physical PC (F1) is captured that way: the need is Windows' own answer.
  {
    sound.state->device = true; std::vector<OutputLook> heard; bool asked = false; Time now = origin;
    OutputWatch watch({soundOutputNow, [&] { return asked; }, [&](const OutputLook& look) { heard.push_back(look); asked = true; }, {}});
    const auto go = [&](std::chrono::milliseconds time) { for (const auto until = now + time; now < until; now += 10ms) watch.tick(now, OutputWatch::Capture::process); };
    go(1700ms); require(heard.empty(), "process loopback with a device was a need");
    sound.state->device = false; watch.changed(); go(1490ms); require(heard.empty(), "a need too early"); go(50ms);
    require(heard == std::vector{OutputLook{silent, false}}, "process loopback without a default device was no need");
  }
  // None, then one comes, then it goes: a need each time, and the stream's own word with it.
  sound.state->device = false; packets = 0;
  run([&] {
    require(soon([&] { return last().now == silent; }) && outputs.statsField() == silence && !packets, "a missing device was not told");
    sound.state->device = true; sound.changed(); require(soon([&] { return packets >= 20 && outputs.statsField() == there; }), "the device that came is not heard");
    require(soon([&] { return last() == OutputLook{Output::there, false}; }), "the device that came was not told");
    sound.state->device = false; sound.changed(); require(soon([&] { return last().now == silent && outputs.statsField() == silence; }), "the device that went was not told");
  });
  require(outputs.statsField().empty(), "known after the capture's end");
  std::cout << "{\"kind\":\"virtual-speaker-capture\",\"substitutedDevices\":true,\"silent\":\"" << outputName(silent) << "\",\"told\":" << told.size() << "}\n";
}

// --- This machine, read only ------------------------------------------------------------
void native() {
  const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  struct Uninit { HRESULT com; ~Uninit() { if (SUCCEEDED(com)) CoUninitialize(); } } uninit{com};
  const auto began = std::chrono::steady_clock::now();
  const auto brief = soundOutputNow(false); const auto middle = std::chrono::steady_clock::now(); const auto full = soundOutputNow(true); const auto ended = std::chrono::steady_clock::now();
  require(!brief.others && brief.now != Output::own && brief.now != Output::other, "whose was not asked");
  // A machine that is streamed without a device of its own plays into the Host's speaker now.
  require((brief.now == Output::there) == (full.now == Output::there || full.now == Output::own || full.now == Output::other), "two looks, two answers");
  require(!virtualSpeakerEndpoint(L"{0.0.0.00000000}.{00000000-0000-0000-0000-000000000000}").has_value(), "an endpoint that does not exist is somebody's");
  const auto us = [](auto value) { return std::chrono::duration_cast<std::chrono::microseconds>(value).count(); };
  // What the question costs the sound thread, once it is asked every two seconds.
  std::vector<int64_t> costs; for (int i = 0; i < 200; ++i) { const auto from = std::chrono::steady_clock::now(); (void)soundOutputNow(i % 2 != 0); costs.push_back(us(std::chrono::steady_clock::now() - from)); std::this_thread::sleep_for(2ms); }
  std::sort(costs.begin(), costs.end()); std::cout << "{\"kind\":\"virtual-speaker-question\",\"asked\":" << costs.size() << ",\"output\":\"" << outputName(full.now) << "\",\"medianUs\":" << costs[costs.size() / 2] << ",\"p95Us\":" << costs[costs.size() * 95 / 100] << ",\"worstUs\":" << costs.back() << "}\n";
  // The real capture: while it reads the default device's own loopback, Windows is not asked at all.
  unsigned looks = 0; SoundOutputs outputs; std::string field;
  OutputWatch watch({[&](bool whose) { ++looks; return soundOutputNow(whose); }, [] { return false; }, [](const OutputLook&) {}, [&](std::optional<bool> there_) { outputs.device(there_); if (there_) field = outputs.statsField(); }});
  Loopback loopback; const bool captured = loopback.available() && !loopback.processCapture();
  std::atomic<bool> stop{false}; std::thread timer([&] { std::this_thread::sleep_for(600ms); stop = true; });
  loopback.run(stop, std::chrono::steady_clock::now(), [](std::vector<uint8_t>) {}, nullptr, nullptr, {}, &watch); timer.join();
  if (captured) require(looks == 0 && field == there, "the capture of a real device asked Windows");
  std::cout << "{\"kind\":\"virtual-speaker-native\",\"output\":\"" << outputName(full.now) << "\",\"others\":" << (full.others ? "true" : "false") << ",\"lookUs\":" << us(middle - began) << ",\"whoseUs\":" << us(ended - middle) << ",\"captured\":" << (captured ? "true" : "false") << ",\"looks\":" << looks << "}\n";
}
}  // namespace

int main() {
  try {
    WSADATA wsa{}; if (WSAStartup(MAKEWORD(2, 2), &wsa)) throw std::runtime_error("Winsock");
    // Every part runs, so one run says all that is wrong.
    const std::pair<const char*, void (*)()> parts[] = {{"words", words}, {"worker", worker}, {"plans", plans}, {"threads", threads}, {"store", store}, {"sources", sources}, {"wholeWay", wholeWay}, {"native", native}}; unsigned failed = 0;
    for (const auto& [name, part] : parts) try { part(); } catch (const std::exception& error) { ++failed; std::cerr << "virtual speaker check failed in " << name << ": " << error.what() << "\n"; }
    std::cout << "{\"kind\":\"virtual-speaker\",\"passed\":" << checks - failed << ",\"failed\":" << failed << "}\n";
    return failed ? 1 : 0;
  } catch (const std::exception& error) { std::cerr << "virtual speaker check failed: " << error.what() << "\n"; return 1; }
}
