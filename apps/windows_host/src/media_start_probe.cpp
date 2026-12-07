// The session worker's real stream start on this desktop (agent.hpp, startStream), run by hand: that its start
// stages (media_start_stages.hpp) leave the worker for the starts they are meant for, and where a start's time
// goes here. On the actual worker Agent with a real capture of the primary monitor, a real encoder and the real
// sound capture; no display change, no input, no service, relay or client. The pictures go nowhere.
//   1. a session's first start shaped as the service hands over an initial viewport (requestId, resizeId, epoch):
//      one worker.media.stages before its stream.info;
//   2. a resize restart of that session: none, and its stream.info carries resizeStages as before;
//   3. a first start without a viewport (another session, another worker): one.
// Host 1.1.57 sent none for 1, which is every current app's start, and no test ran the worker's own start.
// Each start's stages are printed. NOT a real session: the display preparation is a plain wait, and the worker
// runs in this process, not as the service's session worker.
//   4. (once, tiles=1) the tiles of a client that keeps them through a loss: see tilesAfterLoss below.
//   MultitapHostMediaStartProbe [runs=N] [wait=ms] [warm=0|1] [audio=0|1] [trace=0|1] [tiles=0|1]
#include "agent.hpp"
#include "media_start_stages.hpp"
#include <condition_variable>
#include <iostream>
#include <mutex>
using namespace host;
namespace {
unsigned checks = 0;
void require(bool condition, const std::string& reason) { ++checks; if (!condition) throw std::runtime_error(reason); }

struct Sent {
  struct Text { std::string body; std::chrono::steady_clock::time_point at; };
  std::mutex mutex; std::condition_variable changed;
  std::vector<Text> texts; std::vector<std::chrono::steady_clock::time_point> videos; std::vector<std::pair<uint32_t, uint32_t>> records; std::vector<std::string> statuses;
  void status(const std::wstring& value) { try { std::lock_guard lock(mutex); statuses.push_back(utf8(value)); } catch (...) { } }
  void text(std::string body) { { std::lock_guard lock(mutex); texts.push_back({std::move(body), std::chrono::steady_clock::now()}); } changed.notify_all(); }
  void video() { { std::lock_guard lock(mutex); videos.push_back(std::chrono::steady_clock::now()); } changed.notify_all(); }
};
std::string typeOf(const std::string& body) { try { return JsonParser::parse(body).get("type").string(); } catch (...) { return {}; } }
size_t count(Sent& sent, const std::string& type) { std::lock_guard lock(sent.mutex); size_t n = 0; for (const auto& text : sent.texts) if (typeOf(text.body) == type) ++n; return n; }
// What the worker said and recorded, for a failed run.
std::string seenBy(Sent& sent) {
  std::lock_guard lock(sent.mutex); std::string out = " | records:";
  for (const auto& [stage, error] : sent.records) out += " [" + std::to_string(stage) + "," + std::to_string(error) + "]";
  out += " | status:"; for (const auto& status : sent.statuses) out += " \"" + status + "\"";
  out += " | texts:"; for (const auto& text : sent.texts) out += " " + typeOf(text.body);
  return out;
}
// The worker is stopped in order before it is destroyed, also after a failed check.
struct StopInOrder { Agent& worker; std::string session; ~StopInOrder() { try { worker.localControl("{\"type\":\"session.stop\",\"sessionId\":" + jsonQuote(session) + '}'); } catch (...) { } } };
// The worker's failure notices end a wait at once, with their reason.
std::string failureIn(Sent& sent) {
  std::lock_guard lock(sent.mutex);
  for (const auto& text : sent.texts) { const auto type = typeOf(text.body); if (type == "stream.unavailable" || type == "stream.resize.failed") return text.body; }
  return {};
}
// Waits for the n-th stream.info and a video packet after it.
void awaitStart(Sent& sent, size_t infos, const char* what) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
  for (;;) {
    if (const auto failure = failureIn(sent); !failure.empty()) throw std::runtime_error(std::string(what) + ": the worker reported " + failure + seenBy(sent));
    std::chrono::steady_clock::time_point infoAt{}; size_t seen = 0; bool video = false;
    { std::lock_guard lock(sent.mutex);
      for (const auto& text : sent.texts) if (typeOf(text.body) == "stream.info" && ++seen == infos) { infoAt = text.at; break; }
      if (seen == infos) for (const auto at : sent.videos) if (at >= infoAt) { video = true; break; } }
    if (video) return;
    if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error(std::string(what) + (seen == infos ? ": no video followed its stream.info" : ": no stream.info within 30 s") + seenBy(sent));
    std::unique_lock lock(sent.mutex); sent.changed.wait_for(lock, std::chrono::milliseconds(50));
  }
}

struct Monitor { std::string name, identity; RECT bounds{}; };
Monitor primaryMonitor() {
  for (const auto& monitor : currentCaptureMonitors()) if (monitor.primary) return {utf8(monitor.name), utf8(monitor.identity), monitor.bounds};
  throw std::runtime_error("This session lists no primary monitor");
}
// A stream start of the primary monitor as the worker receives it. `resize`: the request fields that an initial
// viewport and a resize restart both carry.
std::string startCommand(const Monitor& monitor, const std::string& session, int epoch, const std::string& resize, bool audio) {
  const auto width = monitor.bounds.right - monitor.bounds.left, height = monitor.bounds.bottom - monitor.bounds.top;
  std::string out = "{\"type\":\"session.start\",\"mode\":\"stream\",\"sessionId\":" + jsonQuote(session) + ",\"monitor\":\"0\"";
  if (epoch >= 0) out += ",\"resizeProtocol\":\"epoch-v1\",\"epoch\":" + std::to_string(epoch);
  if (!resize.empty()) out += ",\"requestId\":" + jsonQuote("q-" + resize) + ",\"resizeId\":" + jsonQuote(resize);
  out += ",\"width\":" + std::to_string(width) + ",\"height\":" + std::to_string(height) + ",\"fps\":60,\"bitrate\":12000000,\"audio\":" + (audio ? "true" : "false");
  out += ",\"captureLeft\":" + std::to_string(monitor.bounds.left) + ",\"captureTop\":" + std::to_string(monitor.bounds.top) + ",\"captureWidth\":" + std::to_string(width) + ",\"captureHeight\":" + std::to_string(height);
  out += ",\"displayDeviceName\":" + jsonQuote(monitor.name) + ",\"captureDisplays\":[{\"name\":" + jsonQuote(monitor.name) + ",\"identity\":" + jsonQuote(monitor.identity);
  out += ",\"left\":" + std::to_string(monitor.bounds.left) + ",\"top\":" + std::to_string(monitor.bounds.top) + ",\"right\":" + std::to_string(monitor.bounds.right) + ",\"bottom\":" + std::to_string(monitor.bounds.bottom) + "}]}";
  return out;
}

struct Options { int runs = 1, waitMs = 324; bool warm = true, audio = true, trace = false, tiles = true; };
bool tracing = false;
void trace(const char* step) { if (tracing) std::cerr << "step: " << step << std::endl; }
// trace=1: a crash names its module and offset before the process ends.
LONG CALLBACK crashNote(EXCEPTION_POINTERS* info) {
  const DWORD code = info->ExceptionRecord->ExceptionCode;
  if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_STACK_OVERFLOW && code != 0xC0000409u) return EXCEPTION_CONTINUE_SEARCH;
  HMODULE module = nullptr; char name[MAX_PATH] = "?";
  if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(info->ExceptionRecord->ExceptionAddress), &module)) GetModuleFileNameA(module, name, MAX_PATH);
  char line[512];
  const int n = std::snprintf(line, sizeof(line), "crash: code %08lX in %s + 0x%llX, thread %lu\n", code, name, static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(info->ExceptionRecord->ExceptionAddress) - reinterpret_cast<uintptr_t>(module)), GetCurrentThreadId());
  DWORD written = 0; if (n > 0) WriteFile(GetStdHandle(STD_ERROR_HANDLE), line, DWORD(n), &written, nullptr);
  return EXCEPTION_CONTINUE_SEARCH;
}
// The one stages packet of a start, which must come before the first stream.info; checked against the wall time.
MediaStartStages stagesOf(Sent& sent, const std::string& session, std::chrono::steady_clock::time_point commanded, const char* what) {
  std::lock_guard lock(sent.mutex);
  std::optional<MediaStartStages> stages; bool infoSeen = false; std::chrono::steady_clock::time_point at{};
  for (const auto& text : sent.texts) {
    const auto type = typeOf(text.body);
    if (type == "stream.info") infoSeen = true;
    if (type != mediaStartStagesType) continue;
    require(!stages, std::string(what) + ": more than one stages packet");
    require(!infoSeen, std::string(what) + ": the stages packet came after the stream.info");
    stages = mediaStartStagesFrom(JsonParser::parse(text.body), session); at = text.at;
    require(stages.has_value(), std::string(what) + ": the service's reader refuses the worker's packet: " + text.body);
  }
  require(stages.has_value(), std::string(what) + ": the worker sent no stages packet");
  const uint64_t parts = uint64_t(stages->preMs) + stages->deviceMs + stages->captureMs + stages->wgcMs + stages->encoderMs + stages->setupMs + stages->audioMs;
  const auto wall = uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(at - commanded).count());
  // Each step is rounded down on its own, so the steps may come to a few milliseconds less than the whole.
  require(parts <= uint64_t(stages->workerMs) + 1 && uint64_t(stages->workerMs) <= parts + 20, std::string(what) + ": the steps do not add up to the whole (" + std::to_string(parts) + " of " + std::to_string(stages->workerMs) + " ms)");
  require(uint64_t(stages->workerMs) <= wall + 1, std::string(what) + ": the whole is longer than the start took here (" + std::to_string(stages->workerMs) + " > " + std::to_string(wall) + " ms)");
  return *stages;
}
std::string stagesJson(const MediaStartStages& stages) {
  std::string out = "{";
  for (const auto& [name, value] : mediaStartStageFields(stages)) { if (out.size() > 1) out += ','; out += '"'; out += name; out += "\":" + std::to_string(value); }
  return out + '}';
}
uint64_t msBetween(std::chrono::steady_clock::time_point from, std::chrono::steady_clock::time_point to) { return uint64_t(std::max<int64_t>(0, std::chrono::duration_cast<std::chrono::milliseconds>(to - from).count())); }
// stream.info n (1-based) and the first video after it, from `from`.
std::pair<uint64_t, uint64_t> infoAndVideo(Sent& sent, size_t n, std::chrono::steady_clock::time_point from) {
  std::lock_guard lock(sent.mutex); size_t seen = 0;
  for (const auto& text : sent.texts) if (typeOf(text.body) == "stream.info" && ++seen == n) { for (const auto at : sent.videos) if (at >= text.at) return {msBetween(from, text.at), msBetween(from, at)}; }
  return {0, 0};
}

void viewportStartThenResize(const Options& options, int run) {
  const auto monitor = primaryMonitor(); const std::string session = "media-start-probe-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(run);
  Sent sent; std::chrono::steady_clock::time_point first{}, second{};
  {
    Agent worker([&](const std::wstring& status) { sent.status(status); }, nullptr, [&](bool text, std::vector<uint8_t> bytes) { if (text) sent.text({bytes.begin(), bytes.end()}); else if (!bytes.empty() && bytes[0] == 1) sent.video(); });
    worker.captureDiagnostic([&](uint32_t stage, uint32_t error) { std::lock_guard lock(sent.mutex); sent.records.push_back({stage, error}); });
    StopInOrder stop{worker, session};
    // As the worker does beside its display preparation (media_warmup.hpp), whose time here is a plain wait.
    if (options.warm) worker.warmMedia(options.audio);
    std::this_thread::sleep_for(std::chrono::milliseconds(options.waitMs));
    first = std::chrono::steady_clock::now();
    trace("viewport start commanded");
    worker.localControl(startCommand(monitor, session, 1, "viewport-1", options.audio));
    trace("viewport start returned");
    awaitStart(sent, 1, "first start with a viewport");
    trace("viewport start has video");
    second = std::chrono::steady_clock::now();
    worker.localControl(startCommand(monitor, session, 2, "resize-2", options.audio));
    trace("resize restart returned");
    awaitStart(sent, 2, "resize restart");
    trace("resize restart has video");
  }
  trace("viewport worker ended");
  const auto stages = stagesOf(sent, session, first, "first start with a viewport");
  require(count(sent, mediaStartStagesType) == 1, "The resize restart sent a stages packet too");
  // The restart still reports its own stages, in its stream.info.
  bool restartStages = false; size_t infos = 0;
  { std::lock_guard lock(sent.mutex); for (const auto& text : sent.texts) if (typeOf(text.body) == "stream.info" && ++infos == 2) restartStages = std::holds_alternative<Json::Object>(JsonParser::parse(text.body).get("resizeStages").value); }
  require(restartStages, "The resize restart's stream.info lost its resizeStages");
  const auto firstTimes = infoAndVideo(sent, 1, first), secondTimes = infoAndVideo(sent, 2, second);
  std::string records = "[";
  { std::lock_guard lock(sent.mutex); for (const auto& [stage, error] : sent.records) { if (records.size() > 1) records += ','; records += '[' + std::to_string(stage) + ',' + std::to_string(error) + ']'; } }
  std::cout << "{\"kind\":\"media-start-probe\",\"run\":" << run << ",\"start\":\"viewport\",\"stages\":" << stagesJson(stages) << ",\"infoMs\":" << firstTimes.first << ",\"videoMs\":" << firstTimes.second
            << ",\"restartInfoMs\":" << secondTimes.first << ",\"restartVideoMs\":" << secondTimes.second << ",\"records\":" << records << "]}\n";
}
void plainStart(const Options& options, int run) {
  const auto monitor = primaryMonitor(); const std::string session = "media-start-probe-plain-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(run);
  Sent sent; std::chrono::steady_clock::time_point began{};
  {
    Agent worker([&](const std::wstring& status) { sent.status(status); }, nullptr, [&](bool text, std::vector<uint8_t> bytes) { if (text) sent.text({bytes.begin(), bytes.end()}); else if (!bytes.empty() && bytes[0] == 1) sent.video(); });
    worker.captureDiagnostic([&](uint32_t stage, uint32_t error) { std::lock_guard lock(sent.mutex); sent.records.push_back({stage, error}); });
    StopInOrder stop{worker, session};
    if (options.warm) worker.warmMedia(options.audio);
    std::this_thread::sleep_for(std::chrono::milliseconds(options.waitMs));
    began = std::chrono::steady_clock::now();
    worker.localControl(startCommand(monitor, session, -1, {}, options.audio));
    awaitStart(sent, 1, "first start without a viewport");
  }
  const auto stages = stagesOf(sent, session, began, "first start without a viewport");
  const auto times = infoAndVideo(sent, 1, began);
  std::cout << "{\"kind\":\"media-start-probe\",\"run\":" << run << ",\"start\":\"plain\",\"stages\":" << stagesJson(stages) << ",\"infoMs\":" << times.first << ",\"videoMs\":" << times.second << "}\n";
}

// tiles-keep-v1 on the worker's own loop (agent.hpp), which no test runs. A client that keeps its tiles opts in,
// tile packets leave, and a stream.recover that names a tile packet the client did not take makes the next tile
// packet say what it follows (TSL2, the packet before the named one), in front of that tick's video. The packets
// after it count on. Needs a screen that mostly rests: tiles are made of pixels that stopped changing.
// `keep` false: a client that did not say it keeps them. The same report then changes nothing in its tiles:
// no packet names what it follows, as with every app before this.
struct Media { int tile = 0; uint32_t sequence = 0, base = 0; uint64_t pts = 0; size_t bytes = 0; std::chrono::steady_clock::time_point at{}; };
struct TileWatch {
  std::mutex mutex; std::condition_variable changed; std::vector<Media> media;
  void packet(const std::vector<uint8_t>& bytes) {
    Media m; m.at = std::chrono::steady_clock::now(); m.bytes = bytes.size();
    if (bytes.size() >= 12) for (unsigned n = 0; n < 8; ++n) m.pts |= uint64_t(bytes[4 + n]) << (8 * n);
    m.tile = multitap::udp::tileKind(bytes.data(), bytes.size()); m.sequence = multitap::udp::tileSequence(bytes.data(), bytes.size());
    if (m.tile == 2 && bytes.size() >= 40) m.base = uint32_t(bytes[36]) | uint32_t(bytes[37]) << 8 | uint32_t(bytes[38]) << 16 | uint32_t(bytes[39]) << 24;
    { std::lock_guard lock(mutex); media.push_back(m); }
    changed.notify_all();
  }
  // Waits until `done` holds for what left so far.
  template <class Done> void await(Done done, int seconds, const std::string& what) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    std::unique_lock lock(mutex);
    while (!done(media)) if (changed.wait_until(lock, deadline) == std::cv_status::timeout && !done(media)) throw std::runtime_error(what);
  }
};
size_t tilePackets(const std::vector<Media>& media, size_t from = 0) { size_t n = 0; for (size_t i = from; i < media.size(); ++i) n += media[i].tile != 0; return n; }
void tilesAfterLoss(const Options& options, bool keep) {
  const auto monitor = primaryMonitor(); const std::string session = std::string("media-start-probe-tiles-") + (keep ? "keep-" : "plain-") + std::to_string(GetCurrentProcessId());
  Sent sent; TileWatch watch; uint32_t named = 0; size_t commandedAt = 0; std::chrono::steady_clock::time_point commanded{};
  {
    Agent worker([&](const std::wstring& status) { sent.status(status); }, nullptr, [&](bool text, std::vector<uint8_t> bytes) {
      if (text) sent.text({bytes.begin(), bytes.end()}); else if (!bytes.empty() && bytes[0] == 1) { watch.packet(bytes); sent.video(); } });
    StopInOrder stop{worker, session};
    if (options.warm) worker.warmMedia(false);
    std::this_thread::sleep_for(std::chrono::milliseconds(options.waitMs));
    worker.localControl(startCommand(monitor, session, -1, {}, false));
    awaitStart(sent, 1, "tiles: start");
    // As the service hands the opt-in of a client that keeps its tiles to the worker ("lt1-mk<n>").
    worker.localControl(keep ? R"({"type":"stream.lossless","protocol":"tiles-v1","moves":true,"keep":true})" : R"({"type":"stream.lossless","protocol":"tiles-v1","moves":true})");
    // Four tile packets, so that the named one is not the first: that one stands on nothing.
    watch.await([](const std::vector<Media>& media) { return tilePackets(media) >= 4; }, 30, "tiles: fewer than four tile packets within 30 s (a screen that keeps changing gets no tiles)");
    uint64_t lastVideo = 0;
    { std::lock_guard lock(watch.mutex); for (const auto& m : watch.media) { if (m.tile) named = m.sequence; else lastVideo = m.pts; } commandedAt = watch.media.size(); }
    // The client took every tile packet before the newest one that left, and the video through `lastVideo`.
    commanded = std::chrono::steady_clock::now();
    worker.localControl(R"({"type":"stream.recover","pts":)" + std::to_string(lastVideo) + R"(,"tiles":)" + std::to_string(named) + '}');
    // The packet that names what it follows, the video of its tick, and two tile packets after it.
    if (!keep) std::this_thread::sleep_for(std::chrono::seconds(2));
    else watch.await([&](const std::vector<Media>& media) {
      for (size_t i = commandedAt; i < media.size(); ++i) if (media[i].tile == 2) { bool video = false; for (size_t n = i + 1; n < media.size(); ++n) video = video || !media[n].tile; return video && tilePackets(media, i + 1) >= 2; }
      return false; }, 20, "tiles: no packet that names what it follows, with its video and two more tile packets, within 20 s of the recover");
  }
  const auto media = watch.media;
  uint32_t expected = 0; size_t based = 0, basedAt = 0, bytesBefore = 0, bytesAfter = 0, packetsAfter = 0;
  for (size_t i = 0; i < media.size(); ++i) {
    const auto& m = media[i]; if (!m.tile) continue;
    require(m.sequence == ++expected, "tiles: packet " + std::to_string(expected) + " carries sequence " + std::to_string(m.sequence));
    if (m.tile == 2) { ++based; if (based == 1) basedAt = i; require(i >= commandedAt, "tiles: a packet named what it follows before any loss was reported"); }
    (i < commandedAt ? bytesBefore : bytesAfter) += m.bytes; packetsAfter += i >= commandedAt;
  }
  require(!media.empty() && tilePackets(media) && [&] { for (const auto& m : media) if (m.tile) return m.tile == 1 && m.sequence == 1; return false; }(), "tiles: the first packet of a session's first source named a packet");
  if (!keep) {
    require(based == 0, "tiles: a client that did not say it keeps its tiles got a packet that names what it follows");
    std::cout << R"({"kind":"media-start-probe","start":"tiles-plain","tilePacketsBefore":)" << (expected - packetsAfter) << R"(,"named":)" << named << R"(,"basedPackets":0,"tilePacketsAfter":)" << packetsAfter << "}" << std::endl;
    return;
  }
  require(based == 1, "tiles: " + std::to_string(based) + " packets named what they follow for one reported loss");
  const auto& answer = media[basedAt];
  require(answer.base + 1 == named, "tiles: the packet follows " + std::to_string(answer.base) + ", the client had taken everything before " + std::to_string(named));
  // In front of its tick's video (tiles carry the tick's PTS less one).
  size_t next = basedAt + 1; while (next < media.size() && media[next].tile) ++next;
  require(next < media.size() && media[next].pts == answer.pts + 1, "tiles: the packet did not leave in front of its tick's video");
  std::cout << R"({"kind":"media-start-probe","start":"tiles-keep","tilePacketsBefore":)" << (expected - packetsAfter) << R"(,"tileBytesBefore":)" << bytesBefore << R"(,"named":)" << named
            << R"(,"basedSequence":)" << answer.sequence << R"(,"base":)" << answer.base << R"(,"basedBytes":)" << answer.bytes << R"(,"basedAfterMs":)" << msBetween(commanded, answer.at)
            << R"(,"tilePacketsAfter":)" << packetsAfter << R"(,"tileBytesAfter":)" << bytesAfter << "}" << std::endl;
}
}

int main(int argc, char** argv) {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);  // as the Host worker (main.cpp): monitors in real pixels
  // As the worker's main thread (main.cpp): COM and Media Foundation for the life of the process. Without it the
  // apartment ends with each capture thread and the next one calls a WinRT factory that C++/WinRT still caches
  // (an access violation in the capture's constructor, seen here before this line was added).
  Runtime runtime;
  Options options;
  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i]; const auto split = argument.find('=');
    const auto key = argument.substr(0, split); const int value = split == std::string::npos ? -1 : std::atoi(argument.c_str() + split + 1);
    if (key == "runs" && value >= 1 && value <= 50) options.runs = value;
    else if (key == "wait" && value >= 0 && value <= 10000) options.waitMs = value;
    else if (key == "warm" && (value == 0 || value == 1)) options.warm = value == 1;
    else if (key == "audio" && (value == 0 || value == 1)) options.audio = value == 1;
    else if (key == "trace" && (value == 0 || value == 1)) options.trace = value == 1;
    else if (key == "tiles" && (value == 0 || value == 1)) options.tiles = value == 1;
    else { std::cerr << "MultitapHostMediaStartProbe [runs=N] [wait=ms] [warm=0|1] [audio=0|1] [trace=0|1] [tiles=0|1]\n"; return 2; }
  }
  tracing = options.trace; if (tracing) AddVectoredExceptionHandler(1, crashNote);
  unsigned failed = 0;
  for (int run = 1; run <= options.runs; ++run) {
    try { viewportStartThenResize(options, run); } catch (const std::exception& error) { ++failed; std::cerr << "viewport start, run " << run << ": " << error.what() << '\n'; }
    try { plainStart(options, run); } catch (const std::exception& error) { ++failed; std::cerr << "plain start, run " << run << ": " << error.what() << '\n'; }
  }
  if (options.tiles) for (const bool keep : {true, false}) try { tilesAfterLoss(options, keep); } catch (const std::exception& error) { ++failed; std::cerr << (keep ? "tiles kept: " : "tiles of a client that does not keep them: ") << error.what() << std::endl; }
  std::cout << "{\"kind\":\"media-start-probe\",\"runs\":" << options.runs << ",\"failed\":" << failed << ",\"checks\":" << checks << ",\"tiles\":" << (options.tiles ? "true" : "false") << ",\"captureStarted\":true,\"displayChanged\":false,\"realSession\":false}\n";
  return failed ? 1 : 0;
}
