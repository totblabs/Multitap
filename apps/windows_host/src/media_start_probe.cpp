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
//   MultitapHostMediaStartProbe [runs=N] [wait=ms] [warm=0|1] [audio=0|1] [trace=0|1]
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

struct Options { int runs = 1, waitMs = 324; bool warm = true, audio = true, trace = false; };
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
    else { std::cerr << "MultitapHostMediaStartProbe [runs=N] [wait=ms] [warm=0|1] [audio=0|1] [trace=0|1]\n"; return 2; }
  }
  tracing = options.trace; if (tracing) AddVectoredExceptionHandler(1, crashNote);
  unsigned failed = 0;
  for (int run = 1; run <= options.runs; ++run) {
    try { viewportStartThenResize(options, run); } catch (const std::exception& error) { ++failed; std::cerr << "viewport start, run " << run << ": " << error.what() << '\n'; }
    try { plainStart(options, run); } catch (const std::exception& error) { ++failed; std::cerr << "plain start, run " << run << ": " << error.what() << '\n'; }
  }
  std::cout << "{\"kind\":\"media-start-probe\",\"runs\":" << options.runs << ",\"failed\":" << failed << ",\"checks\":" << checks << ",\"captureStarted\":true,\"displayChanged\":false,\"realSession\":false}\n";
  return failed ? 1 : 0;
}
