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
//   4. (once, tiles=1) the tiles of a client that keeps them through a loss: see tilesAfterLoss below. It blinks
//      a 48x48 square of its own at the monitor's corner.
//   5. (once, rate=1, off unless asked: it draws a 640x360 window of noise for about ten seconds) the rate the
//      encoder is told: see encoderRate below. rate=N (5 to 600) watches N seconds after the first record
//      instead of four, and prints every record of that time.
//   6. (once, still=1, off unless asked: it covers the primary monitor with one colour for about a minute) a desktop
//      that is drawn again and again without changing is read less often: see stillRepaint below.
// Every part needs the displays to stay as they are while it runs (DisplayWatch below); displays=N starts nothing and
// only says whether they did for N seconds.
//   MultitapHostMediaStartProbe [runs=N] [wait=ms] [warm=0|1] [audio=0|1] [trace=0|1] [tiles=0|1] [rate=0|1|seconds] [still=0|1] [displays=seconds]
#include "agent.hpp"
#include "media_start_stages.hpp"
#include <dwmapi.h>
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
// A session that starts or ends on this desktop switches its displays (the Host's virtual display comes or goes), so
// the monitor a part began on is no longer the one it reads, and its checks fail for a reason that is not the
// worker's. Seen 2026-12-22: a phone connected during one run of stillRepaint and left during another, and the
// failures spoke of a colour that brought no video and of tiles that did not start again (a capture that followed its
// display sends no tiles, agent.hpp). A part's failure therefore says when the displays switched under it. Read every
// 50 ms from what Windows keeps ready for every program (no display query, which could hold a composition up): a
// session's display stays for seconds.
struct DisplayWatch {
  struct Seen { HMONITOR primary = nullptr; std::string text; bool operator==(const Seen& other) const { return primary == other.primary && text == other.text; } };
  static Seen read() {
    Seen seen; seen.primary = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFOEXW info{}; info.cbSize = sizeof(info);
    if (!seen.primary || !GetMonitorInfoW(seen.primary, &info)) { seen.text = "no primary monitor"; return seen; }
    seen.text = utf8(std::wstring(info.szDevice)) + ' ' + std::to_string(info.rcMonitor.right - info.rcMonitor.left) + 'x' + std::to_string(info.rcMonitor.bottom - info.rcMonitor.top)
              + " (monitors: " + std::to_string(GetSystemMetrics(SM_CMONITORS)) + ", desktop " + std::to_string(GetSystemMetrics(SM_CXVIRTUALSCREEN)) + 'x' + std::to_string(GetSystemMetrics(SM_CYVIRTUALSCREEN)) + ')';
    return seen;
  }
  const std::chrono::steady_clock::time_point began = std::chrono::steady_clock::now();
  std::atomic<bool> stop{false}; std::mutex mutex; std::string first; unsigned switches = 0; std::thread thread;
  DisplayWatch() {
    thread = std::thread([this, seen = read()]() mutable {
      while (!stop) {
        Sleep(50);
        auto now = read(); if (now == seen) continue;
        std::lock_guard lock(mutex);
        if (!switches++) first = std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count()) + " ms after it began, from " + seen.text + " to " + now.text;
        seen = std::move(now);
      }
    });
  }
  ~DisplayWatch() { stop = true; if (thread.joinable()) thread.join(); }
  bool switched() { std::lock_guard lock(mutex); return switches != 0; }
  // What it saw; empty while the displays stayed as they were.
  std::string seen() { std::lock_guard lock(mutex); return switches ? std::to_string(switches) + " time" + (switches == 1 ? "" : "s") + ", first " + first : std::string(); }
  // For a failure's line.
  std::string note() { const auto saw = seen(); return saw.empty() ? saw : " [the displays switched under this part (" + saw + "): a session started or ended here, so this failure says nothing about the worker]"; }
};
// A stream start of the primary monitor as the worker receives it. `resize`: the request fields that an initial
// viewport and a resize restart both carry.
// `automaticAt`: an automatic bitrate that starts and stays at this many bits a second (nothing here reports a
// path, so no controller moves it), at `fps`; 0: the fixed 12 Mbps at 60 of the other starts.
std::string startCommand(const Monitor& monitor, const std::string& session, int epoch, const std::string& resize, bool audio, int fps = 60, int automaticAt = 0) {
  const auto width = monitor.bounds.right - monitor.bounds.left, height = monitor.bounds.bottom - monitor.bounds.top;
  std::string out = "{\"type\":\"session.start\",\"mode\":\"stream\",\"sessionId\":" + jsonQuote(session) + ",\"monitor\":\"0\"";
  if (epoch >= 0) out += ",\"resizeProtocol\":\"epoch-v1\",\"epoch\":" + std::to_string(epoch);
  if (!resize.empty()) out += ",\"requestId\":" + jsonQuote("q-" + resize) + ",\"resizeId\":" + jsonQuote(resize);
  out += ",\"width\":" + std::to_string(width) + ",\"height\":" + std::to_string(height) + ",\"fps\":" + std::to_string(fps) + ",\"bitrate\":" + std::to_string(automaticAt ? automaticAt : 12000000) + ",\"audio\":" + (audio ? "true" : "false");
  if (automaticAt) out += ",\"bitrateMode\":\"auto\",\"bitrateMax\":" + std::to_string(automaticAt);
  out += ",\"captureLeft\":" + std::to_string(monitor.bounds.left) + ",\"captureTop\":" + std::to_string(monitor.bounds.top) + ",\"captureWidth\":" + std::to_string(width) + ",\"captureHeight\":" + std::to_string(height);
  out += ",\"displayDeviceName\":" + jsonQuote(monitor.name) + ",\"captureDisplays\":[{\"name\":" + jsonQuote(monitor.name) + ",\"identity\":" + jsonQuote(monitor.identity);
  out += ",\"left\":" + std::to_string(monitor.bounds.left) + ",\"top\":" + std::to_string(monitor.bounds.top) + ",\"right\":" + std::to_string(monitor.bounds.right) + ",\"bottom\":" + std::to_string(monitor.bounds.bottom) + "}]}";
  return out;
}

struct Options { int runs = 1, waitMs = 324, rateSeconds = 4; bool warm = true, audio = true, trace = false, tiles = true, rate = false, still = false; };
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

// A window of the probe's own at the primary monitor's corner, which takes no focus and is shown by a live session
// on this desktop: noise that changes with every composition of the desktop (blinkMs 0), a small square that
// changes its colour every blinkMs, or one colour drawn again with every composition (blinkMs below 0), which
// another() changes once. last() does the same and then draws no more, until drawing is set again.
struct ProbeWindow {
  std::atomic<bool> stop{false}, drawing{true}; std::atomic<uint32_t> painted{0}, shade{0}; std::thread thread;
  std::chrono::steady_clock::time_point another() { const auto at = std::chrono::steady_clock::now(); ++shade; return at; }
  std::chrono::steady_clock::time_point last() { drawing = false; return another(); }
  ProbeWindow(RECT monitor, int width, int height, int blinkMs) {
    thread = std::thread([this, monitor, width, height, blinkMs] {
      WNDCLASSW type{}; type.lpfnWndProc = DefWindowProcW; type.hInstance = GetModuleHandleW(nullptr); type.lpszClassName = L"MultitapHostProbeWindow";
      RegisterClassW(&type);
      const HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, type.lpszClassName, L"", WS_POPUP, monitor.left + (width < monitor.right - monitor.left ? 40 : 0), monitor.top + (height < monitor.bottom - monitor.top ? 40 : 0), width, height, nullptr, nullptr, type.hInstance, nullptr);
      if (!window) return;
      ShowWindow(window, SW_SHOWNOACTIVATE);
      std::vector<uint32_t> pixels(size_t(width) * size_t(height)); BITMAPINFO info{}; info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); info.bmiHeader.biWidth = width; info.bmiHeader.biHeight = -height; info.bmiHeader.biPlanes = 1; info.bmiHeader.biBitCount = 32; info.bmiHeader.biCompression = BI_RGB;
      const auto pump = [] { MSG message; while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&message); DispatchMessageW(&message); } };
      uint64_t state = 0x9E3779B97F4A7C15ull; uint32_t drawn = ~0u;
      while (!stop) {
        pump();
        const uint32_t wanted = shade; if (!drawing && drawn == wanted) { Sleep(2); continue; } drawn = wanted;
        if (blinkMs) std::fill(pixels.begin(), pixels.end(), (blinkMs > 0 ? painted.load() : wanted) & 1 ? 0x00F2A33Au : 0x00303030u);
        else for (auto& pixel : pixels) { state ^= state << 13; state ^= state >> 7; state ^= state << 17; pixel = uint32_t(state >> 24); }
        if (const HDC dc = GetDC(window)) { SetDIBitsToDevice(dc, 0, 0, DWORD(width), DWORD(height), 0, 0, 0, UINT(height), pixels.data(), &info, DIB_RGB_COLORS); ReleaseDC(window, dc); ++painted; }
        // Noise: one paint for each composition; a desktop without one paints every millisecond.
        if (blinkMs > 0) for (int waited = 0; waited < blinkMs && !stop; waited += 20) { Sleep(20); pump(); }
        else if (FAILED(DwmFlush())) Sleep(1);
      }
      DestroyWindow(window); UnregisterClassW(type.lpszClassName, type.hInstance);
    });
  }
  ~ProbeWindow() { stop = true; if (thread.joinable()) thread.join(); }
};

// tiles-keep-v1 on the worker's own loop (agent.hpp), which no test runs. A client that keeps its tiles opts in,
// tile packets leave, and a stream.recover that names a tile packet the client did not take makes the next tile
// packet say what it follows (TSL2, the packet before the named one), in front of that tick's video. The packets
// after it count on. Needs a screen that mostly rests: tiles are made of pixels that stopped changing. A screen
// that rests completely gets none after its first, so the probe changes a 48x48 square of its own every 0.4 s
// (before that, the check passed only while something on the desktop happened to blink).
// `keep` false: a client that did not say it keeps them. The same report then changes nothing in its tiles:
// no packet names what it follows, as with every app before this.
struct Media { int tile = 0; bool key = false; uint32_t sequence = 0, base = 0; uint64_t pts = 0; size_t bytes = 0; std::chrono::steady_clock::time_point at{}; };
struct TileWatch {
  std::mutex mutex; std::condition_variable changed; std::vector<Media> media;
  void packet(const std::vector<uint8_t>& bytes) {
    Media m; m.at = std::chrono::steady_clock::now(); m.bytes = bytes.size(); m.key = bytes.size() > 1 && bytes[1] & 1;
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
    ProbeWindow blink(monitor.bounds, 48, 48, 400);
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
    watch.await([](const std::vector<Media>& media) { return tilePackets(media) >= 4; }, 30, "tiles: fewer than four tile packets within 30 s (a screen that keeps changing gets no tiles) " + std::to_string(blink.painted.load()) + " paints of the probe's own square");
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

// arrival_frame_rate.hpp on the worker's own loop (agent.hpp), which no test runs. A stream paced at 120 with an
// automatic bitrate of 20 Mbps, while a window of noise changes with every composition of the desktop: every
// picture is a changed one, and noise fills whatever budget the encoder gives a frame. Where the desktop composes
// fewer pictures than the pacing (a 60 Hz screen, a virtual GPU held at 60), the worker records what it tells the
// encoder after three such seconds (stage 54): the told rate is lower, and the frames after the record are larger
// by about paced/told. Where it composes as many as the loop ticks, no rate under the pacing is shown and nothing
// is recorded: then the frames a second must be what the pacing holds, and that is all that is checked. Its
// window of noise is 640x360, for about ten seconds.
void encoderRate(const Options& options) {
  constexpr int fps = 120, bitrate = 20000000;
  const auto monitor = primaryMonitor(); const std::string session = "media-start-probe-rate-" + std::to_string(GetCurrentProcessId());
  struct Frame { uint64_t pts = 0; size_t bytes = 0; std::chrono::steady_clock::time_point at{}; };
  Sent sent; std::mutex mutex; std::vector<Frame> frames; std::vector<std::pair<std::chrono::steady_clock::time_point, uint32_t>> records; std::chrono::steady_clock::time_point started{}, ended{}; uint32_t paints = 0;
  {
    ProbeWindow noise(monitor.bounds, 640, 360, 0);
    Agent worker([&](const std::wstring& status) { sent.status(status); }, nullptr, [&](bool text, std::vector<uint8_t> bytes) {
      if (text) { sent.text({bytes.begin(), bytes.end()}); return; }
      if (bytes.size() < 12 || bytes[0] != 1) return;
      uint64_t pts = 0; for (unsigned n = 0; n < 8; ++n) pts |= uint64_t(bytes[4 + n]) << (8 * n);
      { std::lock_guard lock(mutex); if (!frames.empty() && frames.back().pts == pts) frames.back().bytes += bytes.size(); else frames.push_back({pts, bytes.size(), std::chrono::steady_clock::now()}); }
      sent.video(); });
    worker.captureDiagnostic([&](uint32_t stage, uint32_t error) {
      { std::lock_guard lock(sent.mutex); sent.records.push_back({stage, error}); }
      if (stage == arrivalRateRecordStage) { std::lock_guard lock(mutex); records.push_back({std::chrono::steady_clock::now(), error}); } });
    StopInOrder stop{worker, session};
    if (options.warm) worker.warmMedia(false);
    std::this_thread::sleep_for(std::chrono::milliseconds(options.waitMs));
    worker.localControl(startCommand(monitor, session, -1, {}, false, fps, bitrate));
    awaitStart(sent, 1, "rate: start");
    started = std::chrono::steady_clock::now();
    // The third busy second is finished by the first picture of the fourth.
    for (const auto deadline = started + std::chrono::seconds(10);;) {
      { std::lock_guard lock(mutex); if (!records.empty()) break; }
      if (std::chrono::steady_clock::now() >= deadline) {
        // No record. That is right where the frames of the last five seconds came as fast as the loop ticked (the
        // last pacing the worker's statistics named), and a fault anywhere else.
        size_t n = 0, late = 0; { std::lock_guard lock(mutex); n = frames.size(); for (const auto& frame : frames) if (frame.at >= deadline - std::chrono::seconds(5)) ++late; }
        int target = fps; { std::lock_guard lock(sent.mutex); for (const auto& text : sent.texts) try { const auto message = JsonParser::parse(text.body); const auto type = message.get("type").string(); if (type == "stream.info" || type == "stream.stats") { const int value = int(message.get("fpsTarget").number(-1)); if (value > 0) target = value; } } catch (...) { } }
        const uint32_t aSecond = uint32_t(late / 5);
        if (aSecond >= arrivalBusyFrames && arrivalCeiling(aSecond, 0) >= target) {
          std::cout << R"({"kind":"media-start-probe","start":"rate","fps":)" << fps << R"(,"targetKbps":)" << bitrate / 1000 << R"(,"record":false,"paced":)" << target << R"(,"framesASecond":)" << aSecond << R"(,"paints":)" << noise.painted.load() << "}" << std::endl;
          return;
        }
        throw std::runtime_error("rate: no record of the encoder's rate within 10 s (" + std::to_string(noise.painted.load()) + " paints, " + std::to_string(n) + " frames, " + std::to_string(aSecond) + " a second at the end, paced at " + std::to_string(target) + ")" + seenBy(sent));
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    std::this_thread::sleep_for(std::chrono::seconds(options.rateSeconds));
    ended = std::chrono::steady_clock::now(); paints = noise.painted.load();
  }
  // The first record is the one compared; a later one (the desktop went faster, or back) ends the frames compared
  // with it, and every record is printed with its time.
  const uint32_t record = records.front().second; const auto recorded = records.front().first, until = records.size() > 1 ? std::min(records[1].first, ended) : ended;
  const uint32_t told = record & 0xff, paced = record >> 8 & 0xff, peak = record >> 16 & 0xff, fastest = record >> 24;
  require(told >= 30 && told <= paced && paced <= uint32_t(fps), "rate: the record tells " + std::to_string(told) + " of a pacing of " + std::to_string(paced));
  // What the worker told is what the rule gives for what it says it saw.
  { const int ceiling = arrivalCeiling(peak, fastest);
    require(told == std::min(paced, uint32_t(ceiling)), "rate: told " + std::to_string(told) + " for " + std::to_string(peak) + " in a second and a fastest run of " + std::to_string(fastest) + ", paced at " + std::to_string(paced)); }
  // Frames before the record (the first second left out: the start's key frame and its debt) and from half a second after it.
  uint64_t beforeBytes = 0, afterBytes = 0; size_t beforeFrames = 0, afterFrames = 0;
  for (const auto& frame : frames) {
    if (frame.at >= started + std::chrono::seconds(1) && frame.at < recorded) { beforeBytes += frame.bytes; ++beforeFrames; }
    else if (frame.at >= recorded + std::chrono::milliseconds(500) && frame.at < until) { afterBytes += frame.bytes; ++afterFrames; }
  }
  // A second record within about two seconds of the first leaves too few frames at the first one's rate: then the
  // sizes are not compared, and the output says so.
  const bool compared = afterFrames >= 100 || records.size() == 1;
  require(beforeFrames >= 60 && (!compared || afterFrames >= 100), "rate: too few frames to compare (" + std::to_string(beforeFrames) + " before the record, " + std::to_string(afterFrames) + " after)");
  const double beforeSize = double(beforeBytes) / double(beforeFrames), afterSize = afterFrames ? double(afterBytes) / double(afterFrames) : 0;
  const double beforeSeconds = std::chrono::duration<double>(recorded - started - std::chrono::seconds(1)).count(), afterSeconds = std::max(0.001, std::chrono::duration<double>(until - recorded - std::chrono::milliseconds(500)).count());
  const bool lowered = told * 5 <= paced * 4;
  // Every record as [ms after the start, told, paced, most in a second, fastest run], and how long the encoder was
  // told a rate under the pacing from the first record to the end.
  std::string all; uint64_t underMs = 0;
  for (size_t n = 0; n < records.size(); ++n) {
    const uint32_t value = records[n].second; const auto to = n + 1 < records.size() ? std::min(records[n + 1].first, ended) : ended;
    if ((value & 0xff) < (value >> 8 & 0xff) && to > records[n].first) underMs += uint64_t(msBetween(records[n].first, to));
    all += (n ? ",[" : "[") + std::to_string(msBetween(started, records[n].first)) + "," + std::to_string(value & 0xff) + "," + std::to_string(value >> 8 & 0xff) + "," + std::to_string(value >> 16 & 0xff) + "," + std::to_string(value >> 24) + "]";
  }
  // Noise fills a frame's budget (the target over the told rate), so the frames after the record are that large,
  // and larger than before it. The pacing before the record may have been another than at it (the path's rule
  // lowers it for a large picture), so the growth is checked only where it is plain.
  const double budget = double(bitrate) / 8 / double(told);
  if (lowered && compared) {
    require(afterSize >= budget * 0.8, "rate: told " + std::to_string(told) + ", a frame's budget is " + std::to_string(uint64_t(budget)) + " bytes, but the frames after the record are " + std::to_string(uint64_t(afterSize)));
    if (paced * 2 >= told * 3) require(beforeSize <= afterSize * 0.85, "rate: told " + std::to_string(told) + " of " + std::to_string(paced) + ", but the frames grew only from " + std::to_string(uint64_t(beforeSize)) + " to " + std::to_string(uint64_t(afterSize)) + " bytes");
  }
  // What the worker announced: the picture, and each paced rate its statistics named (in order, repeats left out).
  int width = 0, height = 0; std::string pacing;
  { std::lock_guard lock(sent.mutex); int last = -1;
    for (const auto& text : sent.texts) try {
      const auto message = JsonParser::parse(text.body); const auto type = message.get("type").string();
      if (type == "stream.info") { width = int(message.get("width").number()); height = int(message.get("height").number()); }
      if (type != "stream.info" && type != "stream.stats") continue;
      const int value = int(message.get("fpsTarget").number(-1)); if (value < 0 || value == last) continue;
      last = value; if (!pacing.empty()) pacing += ','; pacing += std::to_string(value);
    } catch (...) { } }
  std::cout << R"({"kind":"media-start-probe","start":"rate","fps":)" << fps << R"(,"targetKbps":)" << bitrate / 1000 << R"(,"told":)" << told << R"(,"paced":)" << paced << R"(,"mostInASecond":)" << peak << R"(,"fastestRun":)" << fastest
            << R"(,"recordAfterMs":)" << msBetween(started, recorded) << R"(,"lowered":)" << (lowered ? "true" : "false") << R"(,"paints":)" << paints
            << R"(,"width":)" << width << R"(,"height":)" << height << R"(,"frameBudgetBytes":)" << uint64_t(budget) << R"(,"fpsTargets":[)" << pacing << "]"
            << R"(,"before":{"frames":)" << beforeFrames << R"(,"framesASecond":)" << uint64_t(double(beforeFrames) / beforeSeconds + 0.5) << R"(,"bytesAFrame":)" << uint64_t(beforeSize) << R"(,"kbps":)" << uint64_t(double(beforeBytes) * 8 / beforeSeconds / 1000)
            << R"(},"after":{"frames":)" << afterFrames << R"(,"framesASecond":)" << uint64_t(double(afterFrames) / afterSeconds + 0.5) << R"(,"bytesAFrame":)" << uint64_t(afterSize) << R"(,"kbps":)" << uint64_t(double(afterBytes) * 8 / afterSeconds / 1000)
            << R"(},"compared":)" << (compared ? "true" : "false") << R"(,"watchedMs":)" << msBetween(recorded, ended) << R"(,"underPacingMs":)" << underMs << R"(,"records":[)" << all << "]}" << std::endl;
}

// still-repaint-v1 (still_repaint.hpp) on the worker's own loop (agent.hpp), which no test runs. A window of one
// colour is drawn again with every composition of the desktop, so every tick takes a new frame that changes nothing.
// It covers the monitor: a desktop in use always has something that moves (the first version saw 60 changes a second).
// The rule is for desktops whose frames are costly, so here every frame counts as costly. Wanted: seconds with at
// most 18 frames taken (they were one per composition before), and after them a changed colour sent within 150 ms,
// also when the window draws it once and then stands still (Capture::holdFrames), 20 times. The video is not decoded:
// a refresh (one a second at most) can come within that time too, which explains one in seven, so 19 of the 20 are
// wanted.
// A key frame asked for while it rests (the client lost a picture) starts a tick at once: 20 of them, the middle one
// within 30 ms. Waiting for the rest to end would take 33 ms more on average.
// Tiles asked for again while it rests (the client's are poisoned, rest-resync-v1) start again as they do where the
// loop never rests: a new source (it counts from 1) sends its first packet two or three ticks after it is made, 44 to
// 46 ms measured. 20 times: the middle one within 80 ms and 19 of them within 100 ms. Before, each of those ticks
// waited for a rest to end: 150 ms.
void stillRepaint(const Options& options, bool rule) {
  const auto monitor = primaryMonitor(); const std::string session = std::string("media-start-probe-still-") + (rule ? "on-" : "off-") + std::to_string(GetCurrentProcessId());
  StillRepaint::costlyMs = rule ? 0 : 1e9;
  Sent sent; TileWatch watch; std::vector<double> late, last, keys, tiles; std::vector<std::pair<double, double>> seconds;
  {
    ProbeWindow still(monitor.bounds, int(monitor.bounds.right - monitor.bounds.left), int(monitor.bounds.bottom - monitor.bounds.top), -1);
    Agent worker([&](const std::wstring& status) { sent.status(status); }, nullptr, [&](bool text, std::vector<uint8_t> bytes) {
      if (text) sent.text({bytes.begin(), bytes.end()}); else if (!bytes.empty() && bytes[0] == 1) { watch.packet(bytes); sent.video(); } });
    StopInOrder stop{worker, session};
    if (options.warm) worker.warmMedia(false);
    std::this_thread::sleep_for(std::chrono::milliseconds(options.waitMs));
    worker.localControl(startCommand(monitor, session, -1, {}, false));
    awaitStart(sent, 1, "still: start");
    // Tiles make every tick read its picture back (gpu_capture.hpp), as on a desktop without a GPU.
    worker.localControl(R"({"type":"stream.lossless","protocol":"tiles-v1","moves":true})");
    std::this_thread::sleep_for(std::chrono::seconds(4));
    for (int n = 0; n < (rule ? 25 : 5); ++n) {
      // The first five go on drawing, the others stop with the changed colour.
      const bool stops = n >= 5; still.drawing = true;
      std::this_thread::sleep_for(std::chrono::milliseconds(stops ? 900 + 7 * n : 1400 + 37 * n));
      size_t from; { std::lock_guard lock(watch.mutex); from = watch.media.size(); }
      const auto asked = stops ? still.last() : still.another();
      // The video of the change: a packet that is no small refresh. The window is a solid colour, so size says little;
      // the first video after the paint is taken, and a refresh that happens to come first makes it look early.
      watch.await([&](const std::vector<Media>& media) { for (size_t i = from; i < media.size(); ++i) if (!media[i].tile && media[i].at >= asked) return true; return false; }, 5, "still: no video within 5 s of a changed colour");
      std::lock_guard lock(watch.mutex); for (size_t i = from; i < watch.media.size(); ++i) if (!watch.media[i].tile && watch.media[i].at >= asked) { (stops ? last : late).push_back(double(msBetween(asked, watch.media[i].at))); break; }
    }
    still.drawing = true;
    for (int n = 0; n < (rule ? 20 : 5); ++n) {
      std::this_thread::sleep_for(std::chrono::milliseconds(700 + 13 * n));
      const auto asked = std::chrono::steady_clock::now(); worker.localControl(R"({"type":"stream.keyframe"})");
      watch.await([&](const std::vector<Media>& media) { for (auto m = media.rbegin(); m != media.rend() && m->at >= asked; ++m) if (m->key) return true; return false; }, 5, "still: no key frame within 5 s of asking");
      std::lock_guard lock(watch.mutex); for (const auto& m : watch.media) if (m.key && m.at >= asked) { keys.push_back(double(msBetween(asked, m.at))); break; }
    }
    for (int n = 0; n < (rule ? 20 : 5); ++n) {
      std::this_thread::sleep_for(std::chrono::milliseconds(700 + 13 * n));
      const auto asked = std::chrono::steady_clock::now(); worker.localControl(R"({"type":"stream.lossless","protocol":"tiles-v1","moves":true,"resync":true})");
      const auto restarted = [&](const Media& m) { return m.tile && m.sequence == 1 && m.at >= asked; };
      watch.await([&](const std::vector<Media>& media) { return std::any_of(media.begin(), media.end(), restarted); }, 5, "still: no new tile source within 5 s of asking for the tiles again");
      std::lock_guard lock(watch.mutex); for (const auto& m : watch.media) if (restarted(m)) { tiles.push_back(double(msBetween(asked, m.at))); break; }
    }
  }
  { std::lock_guard lock(sent.mutex); for (const auto& text : sent.texts) try { const auto message = JsonParser::parse(text.body); if (message.get("type").string() == "stream.stats") seconds.push_back({message.get("capturedFps").number(-1), message.get("encodedFps").number(-1)}); } catch (...) { } }
  StillRepaint::costlyMs = 5;
  double fewest = 1e9, most = 0; std::string shown = "[";
  for (const auto& [captured, encoded] : seconds) { fewest = std::min(fewest, captured); most = std::max(most, captured); shown += (shown.size() > 1 ? ",[" : "[") + std::to_string(int(captured)) + ',' + std::to_string(int(encoded)) + ']'; }
  shown += ']'; const double worst = late.empty() ? 1e9 : *std::max_element(late.begin(), late.end());
  std::sort(keys.begin(), keys.end()); std::sort(tiles.begin(), tiles.end()); std::sort(last.begin(), last.end()); const auto inTime = std::count_if(last.begin(), last.end(), [](double ms) { return ms <= 150; });
  std::cout << R"({"kind":"media-start-probe","start":"still","rule":)" << (rule ? "true" : "false") << R"(,"fewestFrames":)" << fewest << R"(,"mostFrames":)" << most << R"(,"changeSeenMs":)" << worst << R"(,"lastChanges":)" << last.size() << R"(,"inTime":)" << inTime << R"(,"lastMedianMs":)" << (last.empty() ? -1 : last[last.size() / 2]) << R"(,"lastWorstMs":)" << (last.empty() ? -1 : last.back()) << R"(,"framesAndSent":)" << shown << "}" << std::endl;
  std::cout << R"({"kind":"media-start-probe","start":"still-key","rule":)" << (rule ? "true" : "false") << R"(,"asked":)" << keys.size() << R"(,"medianMs":)" << keys[keys.size() / 2] << R"(,"worstMs":)" << keys.back() << "}" << std::endl;
  std::cout << R"({"kind":"media-start-probe","start":"still-tiles","rule":)" << (rule ? "true" : "false") << R"(,"asked":)" << tiles.size() << R"(,"medianMs":)" << tiles[tiles.size() / 2] << R"(,"worstMs":)" << tiles.back() << R"(,"within100Ms":)" << std::count_if(tiles.begin(), tiles.end(), [](double ms) { return ms <= 100; }) << "}" << std::endl;
  require(seconds.size() >= 5, "still: fewer than five statistics");
  if (rule) require(keys[keys.size() / 2] <= 30, "still: a key frame asked for came after " + std::to_string(keys[keys.size() / 2]) + " ms");
  const auto tilesInTime = std::count_if(tiles.begin(), tiles.end(), [](double ms) { return ms <= 100; });
  if (rule) require(tiles.size() == 20 && tiles[tiles.size() / 2] <= 80 && tilesInTime >= 19, "still: tiles asked for again started after " + std::to_string(tiles[tiles.size() / 2]) + " ms for the middle one, " + std::to_string(tilesInTime) + " of 20 within 100 ms");
  if (rule) { require(fewest <= 18, "still: no second with at most 18 frames: the loop did not rest"); require(worst <= 150, "still: a change came " + std::to_string(worst) + " ms after it was drawn"); require(last.size() == 20 && inTime >= 19, "still: only " + std::to_string(inTime) + " of 20 last changes came within 150 ms"); }
  else require(fewest >= 25, "still: without the rule the loop took only " + std::to_string(fewest) + " frames in a second, so this desktop shows nothing");
}
}

int main(int argc, char** argv) {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);  // as the Host worker (main.cpp): monitors in real pixels
  // As the worker's main thread (main.cpp): COM and Media Foundation for the life of the process. Without it the
  // apartment ends with each capture thread and the next one calls a WinRT factory that C++/WinRT still caches
  // (an access violation in the capture's constructor, seen here before this line was added).
  Runtime runtime;
  Options options; int watchSeconds = 0;
  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i]; const auto split = argument.find('=');
    const auto key = argument.substr(0, split); const int value = split == std::string::npos ? -1 : std::atoi(argument.c_str() + split + 1);
    if (key == "runs" && value >= 1 && value <= 50) options.runs = value;
    else if (key == "wait" && value >= 0 && value <= 10000) options.waitMs = value;
    else if (key == "warm" && (value == 0 || value == 1)) options.warm = value == 1;
    else if (key == "audio" && (value == 0 || value == 1)) options.audio = value == 1;
    else if (key == "trace" && (value == 0 || value == 1)) options.trace = value == 1;
    else if (key == "tiles" && (value == 0 || value == 1)) options.tiles = value == 1;
    else if (key == "rate" && value >= 0 && value <= 600) { options.rate = value != 0; options.rateSeconds = std::max(value, 4); }
    else if (key == "still" && (value == 0 || value == 1)) options.still = value == 1;
    else if (key == "displays" && value >= 1 && value <= 3600) watchSeconds = value;
    else { std::cerr << "MultitapHostMediaStartProbe [runs=N] [wait=ms] [warm=0|1] [audio=0|1] [trace=0|1] [tiles=0|1] [rate=0|1|seconds] [still=0|1] [displays=seconds]\n"; return 2; }
  }
  if (watchSeconds) {
    DisplayWatch displays; std::cout << "displays: " << DisplayWatch::read().text << std::endl;
    std::this_thread::sleep_for(std::chrono::seconds(watchSeconds));
    const auto saw = displays.seen(); std::cout << "displays: " << (saw.empty() ? "no switch in " + std::to_string(watchSeconds) + " s" : "switched " + saw) << std::endl;
    return 0;
  }
  tracing = options.trace; if (tracing) AddVectoredExceptionHandler(1, crashNote);
  unsigned failed = 0, switched = 0;
  // Each part under its own watch of the displays (DisplayWatch): a failure names a switch under it, and the last
  // line counts the parts that saw one, failed or not.
  const auto part = [&](const std::string& name, const std::function<void()>& run) {
    DisplayWatch displays;
    try { run(); } catch (const std::exception& error) { ++failed; std::cerr << name << ": " << error.what() << displays.note() << std::endl; }
    if (displays.switched()) ++switched;
  };
  for (int run = 1; run <= options.runs; ++run) {
    part("viewport start, run " + std::to_string(run), [&] { viewportStartThenResize(options, run); });
    part("plain start, run " + std::to_string(run), [&] { plainStart(options, run); });
  }
  if (options.tiles) for (const bool keep : {true, false}) part(keep ? "tiles kept" : "tiles of a client that does not keep them", [&] { tilesAfterLoss(options, keep); });
  if (options.rate) part("encoder rate", [&] { encoderRate(options); });
  if (options.still) for (const bool rule : {false, true}) part(rule ? "still desktop" : "still desktop without the rule", [&] { stillRepaint(options, rule); });
  // displayChanged: this probe changes no display. partsWithADisplaySwitch: parts during which the desktop's displays
  // switched all the same (another session's doing).
  std::cout << "{\"kind\":\"media-start-probe\",\"runs\":" << options.runs << ",\"failed\":" << failed << ",\"checks\":" << checks << ",\"tiles\":" << (options.tiles ? "true" : "false") << ",\"rate\":" << (options.rate ? "true" : "false") << ",\"captureStarted\":true,\"displayChanged\":false,\"partsWithADisplaySwitch\":" << switched << ",\"realSession\":false}\n";
  return failed ? 1 : 0;
}
