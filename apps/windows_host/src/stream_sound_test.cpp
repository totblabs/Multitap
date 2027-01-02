// sound-over-size-v1 (stream_sound.hpp): the sound of a session while its picture changes its size. First the rules with packets
// made here, then the real capture's loop, then the worker's real Agent with a real encoder; the sound devices are substituted
// (sound_device_fixture.hpp) and the desktop is a colour, so nothing of this PC is captured, heard or changed.
#include "agent.hpp"
#include "opus_audio.hpp"
#include "sound_device_fixture.hpp"
#include "stream_sound.hpp"
#include <condition_variable>
#include <fstream>
#include <iostream>
#include <sstream>

namespace stream_sound_test {
using namespace host;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
int checks = 0;
void require(bool value, const std::string& why) { ++checks; if (!value) throw std::runtime_error(why); }
template <class F> bool soon(F done, std::chrono::milliseconds most = 5000ms) { for (const auto end = Clock::now() + most; Clock::now() < end; std::this_thread::sleep_for(1ms)) if (done()) return true; return done(); }
struct Apartment { HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED); ~Apartment() { if (SUCCEEDED(com)) CoUninitialize(); } };

// --- The rules -----------------------------------------------------------------------------
struct Sent { int epoch; uint64_t number; };
// A capture whose packets this test hands over itself.
struct Desk {
  std::mutex mutex; std::vector<Sent> sent; std::atomic<StreamSound::Line*> line{nullptr}; std::atomic<int> opened{0}, ended{0}; std::atomic<bool> device{true}, hold{false};
  StreamSound sound{[this](std::vector<uint8_t> packet) { uint64_t pts = 0; for (int i = 7; i >= 0; --i) pts = pts << 8 | packet[size_t(4 + i)]; std::lock_guard lock(mutex); sent.push_back({packet[2] | packet[3] << 8, pts}); }};
  void start(StreamSound::Form form, Clock::time_point beginning = Clock::now()) {
    sound.start(form, form.opus, beginning, [this](StreamSound::Line& own) {
      ++opened; while (hold) std::this_thread::sleep_for(1ms);
      own.opened(device); if (own.begins()) { line = &own; while (!own.stopping()) std::this_thread::sleep_for(1ms); line = nullptr; }
      ++ended;
    });
  }
  // The loop takes what there is to take, then hands over one packet of 10 ms.
  std::optional<Clock::time_point> take() { return line.load()->take(); }
  void packet(uint64_t number, size_t bytes = 160) { line.load()->out(mediaPacket(2, number, std::vector<uint8_t>(bytes))); }
  std::vector<Sent> taken() { std::lock_guard lock(mutex); return std::exchange(sent, {}); }
  std::string text() { std::string out; for (const auto& one : taken()) out += std::to_string(one.epoch) + ':' + std::to_string(one.number) + ' '; return out; }
};
const StreamSound::Form opus{"s", true, false}, pcm{"s", false, false};

void rules() {
  const auto t0 = Clock::now();
  {
    // A stream's start: no packet before the stream.info, four at once behind its key frame, then each as it comes.
    Desk desk; require(!desk.sound.offer("s") && !desk.sound.adopt(opus), "nothing was kept"); desk.start(opus, t0);
    require(desk.sound.opus() && desk.sound.available(1000ms) && !desk.line, "opened, and waiting for the stream.info");
    desk.sound.turn(7, t0); require(soon([&] { return desk.line.load() != nullptr; }) && desk.take() == std::optional(t0) && !desk.take(), "the first turn, once");
    for (uint64_t n = 1; n <= 9; ++n) desk.packet(n); require(desk.text().empty(), "sound before the first key frame, which the relay and the apps drop");
    desk.sound.keyFrame(6); require(desk.text().empty(), "another epoch's key frame"); desk.sound.keyFrame(7); require(desk.text() == "7:6 7:7 7:8 7:9 ", "the newest 40 ms at once behind the key frame");
    desk.packet(10); desk.sound.keyFrame(7); desk.packet(11); require(desk.text() == "7:10 7:11 ", "then each once, whatever key frames come");
    // A new size: the sound goes on in the old epoch until the turn, in the new one from it, and nothing of the old one after it.
    desk.sound.keep(); desk.sound.hush(); desk.sound.streamEnded(); desk.packet(12); desk.packet(13); require(desk.text() == "7:12 7:13 ", "the sound ended with the picture");
    require(!desk.sound.offer("other") && desk.opened == 1, "another session's"); desk.sound.keep(); require(desk.sound.offer("s") && desk.sound.adopt(opus) && desk.opened == 1 && desk.ended == 0, "the same capture in the next stream");
    desk.packet(14); require(desk.text() == "7:14 ", "until the new stream.info in the epoch the client has");
    const auto t1 = t0 + 3s; desk.sound.turn(8, t1); desk.packet(15); require(desk.text().empty(), "a packet of the old time after the turn");
    require(desk.take() == std::optional(t1), "the new time base"); for (uint64_t n = 16; n <= 21; ++n) desk.packet(n); desk.sound.keyFrame(7); require(desk.text().empty(), "a key frame of the stream before");
    desk.sound.keyFrame(8); desk.packet(22); require(desk.text() == "8:18 8:19 8:20 8:21 8:22 ", "the new epoch, from its key frame on");
    desk.sound.stop(); require(desk.ended == 1 && !desk.line, "the session's end stops it");
  }
  {
    // The key frame comes before the capture's loop took the turn: nothing waits for the next one.
    Desk desk; desk.start(opus, t0); desk.sound.turn(1, t0); desk.sound.keyFrame(1); require(soon([&] { return desk.line.load() != nullptr; }), "begun"); (void)desk.take(); desk.packet(1); require(desk.text() == "1:1 ", "sound that waits for a key frame that has passed");
  }
  {
    // No key frame comes (a picture that stands still, an encoder that is late): a second, then the sound goes on without.
    Desk desk; desk.start(pcm, t0); desk.sound.turn(1, t0); require(soon([&] { return desk.line.load() != nullptr; }), "begun"); (void)desk.take();
    uint64_t n = 0; const auto from = Clock::now(); std::string first; while (first.empty() && Clock::now() - from < 5s) { desk.packet(++n, 1920); first = desk.text(); std::this_thread::sleep_for(10ms); }
    require(Clock::now() - from >= 1s && Clock::now() - from < 4s && first == "1:" + std::to_string(n - 4) + " 1:" + std::to_string(n - 3) + " 1:" + std::to_string(n - 2) + " 1:" + std::to_string(n - 1) + " 1:" + std::to_string(n) + ' ', "sound without a key frame: " + first);
  }
  {
    // Turns that follow each other before the loop looks: the last one counts.
    Desk desk; desk.start(opus, t0); desk.sound.turn(1, t0); require(soon([&] { return desk.line.load() != nullptr; }), "begun"); desk.sound.turn(2, t0 + 1s); desk.sound.keyFrame(1); desk.packet(1); require(desk.text().empty(), "a turn that was overtaken");
    require(desk.take() == std::optional(t0 + 1s) && !desk.take(), "the last turn"); desk.packet(2); desk.sound.keyFrame(2); require(desk.text() == "2:2 ", "and its epoch");
  }
  // What is not the same capture is a new one: another format, a muted PC, another session; and a kept one that nobody takes ends with the next stream.
  for (const auto& other : {pcm, StreamSound::Form{"s", true, true}}) { Desk desk; desk.start(opus, t0); desk.sound.turn(1, t0); desk.sound.keep(); require(desk.sound.offer("s") && !desk.sound.adopt(other) && desk.ended == 1, "a capture of another form went on"); }
  { Desk desk; desk.start(opus, t0); desk.sound.turn(1, t0); desk.sound.keep(); require(!desk.sound.offer("t") && !desk.sound.adopt({"t", true, false}) && desk.ended == 1, "another session took this one's sound"); }
  { Desk desk; desk.start(opus, t0); desk.sound.turn(1, t0); desk.sound.keep(); require(desk.sound.offer("s"), "kept"); desk.sound.streamEnded(); require(desk.ended == 1, "a start that failed left the sound running"); }
  {
    // An end that is no change of the size: silent at once, and its thread is over when the stream is.
    Desk desk; desk.start(opus, t0); desk.sound.turn(1, t0); desk.sound.keyFrame(1); require(soon([&] { return desk.line.load() != nullptr; }), "begun"); (void)desk.take(); auto* const line = desk.line.load(); line->out(mediaPacket(2, 1, {1})); desk.sound.hush(); line->out(mediaPacket(2, 2, {1}));
    require(desk.text() == "1:1 ", "sound after the stream's end"); desk.sound.streamEnded(); require(desk.ended == 1, "its thread"); desk.sound.keep(); require(!desk.sound.offer("s"), "an ended sound was kept");
  }
  // Told to stop before its stream.info: no wait for one. And a capture that Windows holds does not hold the stream.info longer than asked.
  { Desk desk; desk.start(opus, t0); require(desk.sound.available(1s), "there"); desk.sound.stop(); require(desk.ended == 1 && !desk.sound.available(0ms) && !desk.sound.opus(), "stopped before it began"); }
  { Desk desk; desk.hold = true; desk.start(opus, t0); const auto from = Clock::now(); require(!desk.sound.available(50ms) && Clock::now() - from < 2s, "waited for a device that does not open"); desk.hold = false; }
  { Desk desk; desk.device = false; desk.start(opus, t0); require(!desk.sound.available(1s), "a desktop without a device"); desk.sound.turn(1, t0); require(soon([&] { return desk.line.load() != nullptr; }), "begun");
    desk.sound.keep(); require(desk.sound.offer("s") && desk.sound.adopt(opus), "the same one"); const auto from = Clock::now(); require(!desk.sound.available(3s) && Clock::now() - from < 250ms, "still none, and not waited for"); desk.line.load()->device(true); require(desk.sound.available(3s), "one that came meanwhile"); }
}

// --- The capture's loop ----------------------------------------------------------------------
// The stream begins anew in the middle of what plays: every 10 ms once, in order, its times on the new beginning and as far from
// the moment it played as before.
void loop() {
  Apartment apartment; soundfixture::Devices devices; devices.state->device = true; devices.state->counts = true;
  struct Turns final : SoundTurns { std::mutex mutex; std::optional<Clock::time_point> next; std::atomic<int> looks{0}; std::atomic<bool> there{false};
    std::optional<Clock::time_point> take() override { ++looks; std::lock_guard lock(mutex); return std::exchange(next, std::nullopt); } void device(bool value) override { there = value; } } turns;
  const auto first = Clock::now(); std::mutex mutex; struct Packet { int number; int64_t pts; }; std::vector<Packet> packets; std::vector<size_t> turned;
  std::atomic<bool> stop{false}; std::vector<Clock::time_point> beginnings{first};
  std::thread runner([&] { Apartment own; Loopback loopback; loopback.run(stop, first, [&](std::vector<uint8_t> bytes) { int64_t pts = 0; for (int i = 7; i >= 0; --i) pts = pts << 8 | bytes[size_t(4 + i)]; std::lock_guard lock(mutex); packets.push_back({soundfixture::numberOf(bytes), pts}); }, nullptr, nullptr, {}, nullptr, &turns); });
  const auto count = [&] { std::lock_guard lock(mutex); return packets.size(); };
  struct Join { std::atomic<bool>& stop; std::thread& runner; ~Join() { stop = true; if (runner.joinable()) runner.join(); } } join{stop, runner};
  require(soon([&] { return count() >= 40; }) && turns.there, "the capture runs");
  for (int i = 0; i < 5; ++i) { const auto next = first + 137ms * (i + 1); { std::lock_guard both(turns.mutex); turns.next = next; } require(soon([&] { std::lock_guard lock(turns.mutex); return !turns.next; }), "the turn is taken"); beginnings.push_back(next); { std::lock_guard lock(mutex); turned.push_back(packets.size()); } const auto now = count(); require(soon([&] { return count() >= now + 12; }), "and the sound goes on"); }
  stop = true; runner.join();
  // Which beginning each packet counts from: the jump of 137 ms in the times says it. `turned` is within a packet or two.
  size_t at = 0; int64_t worst = 0;
  for (size_t i = 1; i < packets.size(); ++i) {
    require(packets[i].number == packets[i - 1].number + 1, "sound twice or left out at a new beginning: " + std::to_string(packets[i - 1].number) + " then " + std::to_string(packets[i].number));
    int64_t step = packets[i].pts - packets[i - 1].pts; if (step < 0) { step += 137000; ++at; require(at <= turned.size() && i <= turned[at - 1] + 2 && i + 2 >= turned[at - 1], "the new time came late"); } worst = std::max<int64_t>(worst, std::llabs(step - 10000));
  }
  require(at == 5 && worst <= 400, "five new beginnings without a break in the times: " + std::to_string(at) + ", " + std::to_string(worst) + " us");
  std::cout << "{\"kind\":\"stream-sound-loop\",\"packets\":" << packets.size() << ",\"turns\":" << at << ",\"worstStepUs\":" << worst << "}\n";
}

// --- The worker's Agent ------------------------------------------------------------------------
struct Event { char what; int epoch; uint64_t pts; bool key; int number; Clock::time_point at; };
struct Worker {
  std::mutex mutex; std::vector<Event> events; std::vector<std::string> texts; std::atomic<int> desk{120};
  Agent agent{[](const std::wstring&) {}, nullptr, [this](bool text, std::vector<uint8_t> bytes) { take(text, std::move(bytes)); }};
  Worker() {
    Agent::LockLook look; look.unlocked = [] { return true; }; look.desktop = [] { return true; };
    look.picture = [this](std::vector<uint8_t>& out, int w, int h, RECT& area) { out.assign(size_t(w) * h * 4, uint8_t(desk.load())); area = {0, 0, 1920, 1080}; return true; };
    agent.lockLook(look);
  }
  ~Worker() { agent.stop(); }
  void take(bool text, std::vector<uint8_t> bytes) {
    std::lock_guard lock(mutex); const auto now = Clock::now();
    if (text) { texts.emplace_back(bytes.begin(), bytes.end()); if (texts.back().find("\"type\":\"stream.info\"") != std::string::npos) { const auto info = JsonParser::parse(texts.back()); events.push_back({'i', int(info.get("epoch").number()), 0, false, info.get("audio").get("available").boolean() ? 1 : 0, now}); } return; }
    if (bytes.size() < 12 || (bytes[0] != 1 && bytes[0] != 2)) return;
    uint64_t pts = 0; for (int i = 7; i >= 0; --i) pts = pts << 8 | bytes[size_t(4 + i)]; const bool video = bytes[0] == 1;
    events.push_back({video ? 'v' : 's', bytes[2] | bytes[3] << 8, pts, video && (bytes[1] & 1) != 0, video ? 0 : bytes.size() == 12 + 1920 ? soundfixture::numberOf(bytes) : bytes[12] | bytes[13] << 8, now});
  }
  std::vector<Event> all() { std::lock_guard lock(mutex); return events; }
  size_t sounds(int epoch) { std::lock_guard lock(mutex); size_t n = 0; for (const auto& e : events) n += e.what == 's' && e.epoch == epoch; return n; }
  std::string last() { std::lock_guard lock(mutex); return texts.empty() ? "" : texts.back(); }
};
std::string start(int epoch, bool opusAsked, const std::string& session = "s1", int width = 640) {
  return R"({"type":"session.start","sessionId":")" + session + R"(","mode":"stream","resizeProtocol":"epoch-v1","requestId":"r1","resizeId":"z1","epoch":)" + std::to_string(epoch) + R"(,"lockStreamProtocol":"lock-stream-v1")" + (opusAsked ? R"(,"audioCodec":"opus")" : "") +
    R"(,"width":)" + std::to_string(width) + R"(,"height":400,"fps":60,"bitrate":4000000,"audio":true,"monitor":"0","captureLeft":0,"captureTop":0,"captureWidth":640,"captureHeight":400,"displayDeviceName":"","captureDisplays":[{"left":0,"top":0,"right":640,"bottom":400,"name":"\\\\.\\NOTHERE9","identity":"none"}]})";
}
void sizes(bool opusAsked) {
  Apartment apartment; soundfixture::Devices devices; devices.state->device = true; devices.state->counts = true;
  constexpr int changes = 6; Worker w; int longest = 0;
  w.agent.desktopAsItIs(JsonParser::parse(start(1, opusAsked))); require(soon([&] { return w.sounds(1) >= 30; }, 15s), "the stream and its sound: " + w.last());
  const unsigned asked = devices.state->asked;
  for (int epoch = 2; epoch <= 1 + changes; ++epoch) {
    w.agent.suspendForSize();
    // Windows gives the display its new mode: as long as that takes the client has its sound.
    const size_t from = w.sounds(epoch - 1); std::this_thread::sleep_for(epoch % 2 ? 300ms : 40ms); const size_t during = w.sounds(epoch - 1) - from; require(during >= (epoch % 2 ? 15u : 1u), "silence while the display changes: " + std::to_string(during) + " packets");
    w.desk = 60 + epoch * 10; w.agent.desktopAsItIs(JsonParser::parse(start(epoch, opusAsked, "s1", epoch % 2 ? 640 : 800))); require(soon([&] { return w.sounds(epoch) >= 30; }, 15s), "the sound in the new size: " + w.last());
  }
  require(devices.state->asked == asked, "a new size opened the sound device again");
  w.agent.suspendStreaming(); const auto ended = w.all().size(); std::this_thread::sleep_for(60ms); const auto events = w.all(); require(events.size() == ended, "something after the stream's end");
  int epoch = 0, keyed = 0, number = -1, sequence = -1, burst = 0; uint64_t key = 0, before = 0; Clock::time_point infoAt{}, keyAt{};
  for (const auto& e : events) {
    if (e.what == 'i') { epoch = e.epoch; infoAt = e.at; require(e.number == 1, "a stream.info without sound"); sequence = -1; }
    else if (e.what == 'v') { require(e.epoch == epoch, "a picture of another epoch"); if (e.key && keyed != epoch) { keyed = epoch; key = e.pts; keyAt = e.at; burst = 0; } }
    else {
      require(e.epoch == epoch, "sound of an epoch the client has left, or has not yet"); require(keyed == epoch, "sound before the first key frame of its epoch: nobody takes it");
      if (opusAsked) { require(sequence < 0 || e.number == sequence + 1, "the numbers of the Opus packets"); if (sequence >= 0) require(std::llabs(int64_t(e.pts - before) - 10000) <= 400, "the times of the sound in one epoch: " + std::to_string(int64_t(e.pts - before)) + " us at number " + std::to_string(e.number) + " of epoch " + std::to_string(e.epoch)); else require(e.number < 300, "the numbers did not begin anew"); sequence = e.number; }
      else { require(e.number > number, "sound twice, or older than what was heard: " + std::to_string(e.number) + " after " + std::to_string(number)); 
        // What was left out is the sound from the stream.info to the key frame but for its newest 40 ms.
        if (const int left = e.number - number - 1; number >= 0 && left) { longest = std::max(longest, left); require(!burst && left * 10 <= std::chrono::duration_cast<std::chrono::milliseconds>(keyAt - infoAt).count() + 20, "sound left out at a new size: " + std::to_string(left * 10) + " ms"); }
        number = e.number; }
      // In step with the picture: the sound that leaves with the key frame is at most the 40 ms an app gathers, and the one packet on its way, older.
      if (!burst++) require(e.pts + 75000 >= key && e.pts <= key + 2000000, "the first sound is " + std::to_string(int64_t(e.pts) - int64_t(key)) + " us from its picture");
      before = e.pts;
    }
  }
  require(epoch == 1 + changes, "every size had its stream");
  std::cout << "{\"kind\":\"stream-sound-sizes\",\"opus\":" << (opusAsked ? "true" : "false") << ",\"changes\":" << changes << (opusAsked ? "" : ",\"longestLeftOutMs\":" + std::to_string(longest * 10)) << "}\n";
}
// Ends that are no change of the size, each of them with its sound: a stop, another session, a stream without sound.
void ends() {
  Apartment apartment; soundfixture::Devices devices; devices.state->device = true; devices.state->counts = true;
  Worker w; const auto quiet = [&] { const auto n = w.all().size(); std::this_thread::sleep_for(60ms); return w.all().size() == n; };
  w.agent.desktopAsItIs(JsonParser::parse(start(1, true))); require(soon([&] { return w.sounds(1) >= 5; }, 15s), "the stream and its sound");
  w.agent.suspendForSize(); w.agent.suspendStreaming(); require(quiet(), "a session that ended during a new size went on sounding");
  w.agent.desktopAsItIs(JsonParser::parse(start(2, true))); require(soon([&] { return w.sounds(2) >= 5; }, 15s), "the next one"); auto asked = devices.state->asked.load();
  w.agent.suspendForSize(); w.agent.desktopAsItIs(JsonParser::parse(start(3, true, "s2"))); require(soon([&] { return w.sounds(3) >= 5; }, 15s) && devices.state->asked > asked, "another session has a capture of its own");
  w.agent.suspendForSize(); auto silent = start(4, true, "s2"); const std::string on = "\"audio\":true"; silent.replace(silent.find(on), on.size(), "\"audio\":false"); w.agent.desktopAsItIs(JsonParser::parse(silent));
  require(soon([&] { for (const auto& e : w.all()) if (e.what == 'v' && e.epoch == 4) return true; return false; }, 15s) && !w.sounds(4), "a stream that asked for no sound"); { const auto n = w.sounds(3); std::this_thread::sleep_for(60ms); require(w.sounds(3) == n, "and the one before it is over"); }
  // The sound device goes while the size changes, and comes back: no more than before, the sound goes on by itself.
  w.agent.desktopAsItIs(JsonParser::parse(start(5, true, "s2"))); require(soon([&] { return w.sounds(5) >= 5; }, 15s), "with sound again");
  w.agent.suspendForSize(); devices.state->device = false; std::this_thread::sleep_for(30ms); w.agent.desktopAsItIs(JsonParser::parse(start(6, true, "s2"))); std::this_thread::sleep_for(200ms); devices.state->device = true; devices.changed();
  require(soon([&] { return w.sounds(6) >= 20; }, 15s), "a device that went away during the change"); w.agent.stop();
}
// The Host's service ends only the picture for a new size, in both ways it changes one, and the whole stream everywhere else. Read
// from its source: a real change of the size needs a display and a server (tools/windows-desktop-qa/size-sound.mjs).
void service() {
  std::ifstream file(MULTITAP_SERVICE_SOURCE); std::stringstream text; text << file.rdbuf(); const auto code = text.str();
  const auto count = [&](const std::string& what) { int n = 0; for (size_t at = code.find(what); at != std::string::npos; at = code.find(what, at + 1)) ++n; return n; };
  require(count("const auto endPicture=[&]{displayCalls.in(DisplayCall::captureEnd,[&]{worker.suspendForSize();});};") == 1 && count("suspendForSize") == 1, "a new size ends the sound with the picture");
  require(count("endPicture();") == 2, "the two ways a size changes");
}
}
int main() {
  using namespace stream_sound_test;
  try { service(); rules(); loop(); sizes(false); sizes(true); ends(); std::cout << "{\"kind\":\"stream-sound\",\"passed\":" << checks << "}\n"; return 0; }
  catch (const std::exception& error) { std::cerr << "stream sound check failed: " << error.what() << "\n"; return 1; }
}
