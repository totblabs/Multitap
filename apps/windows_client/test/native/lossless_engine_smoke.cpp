// Lossless tiles on the single-output engine (RemoteMediaSession / RemoteEngine)
// with this PC's real GPU: the hardware H.264 decoder where there is one and
// shared GPU textures for Flutter (texturePath 1), as a Windows client streams
// one monitor. Field case (2026-11-19, Windows app 1.1.32, one 1920x1080
// output on an NVIDIA vGPU): the Host reported every tile present, yet the
// client's picture of a still page had the 4:2:0 colour bleed of the video on
// every coloured element. H.264 comes from the Microsoft encoder MFT; tiles are
// a coloured pattern like a web page's label (orange, white strokes). The
// published picture is read back (RemoteEngine::Latest) and compared exactly
// with what the CPU compositor makes of the same packets. The Flutter registrar
// is a fixture; nothing is shown.
#include "remote_media_session.h"
#include "../../../../native/windows_video/lossless_tiles.hpp"
#include <codecapi.h>
#include <mferror.h>
#include <wmcodecdsp.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <intrin.h>
#include <iostream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;
using V = flutter::EncodableValue;
using Clock = std::chrono::steady_clock;
namespace {
unsigned checks = 0;
// Parts whose own timing never stayed inside what they test (a busy machine): they prove nothing either way.
unsigned notMeasured = 0;
// A part that needs a graphics card, on a machine without one.
struct NoCard : std::runtime_error { using std::runtime_error::runtime_error; };
void needCard(bool found) { if (!found) throw NoCard("No hardware adapter on this PC"); }
void require(bool ok, const std::string& reason) { ++checks; if (!ok) throw std::runtime_error(reason); }
void check(HRESULT hr, const std::string& reason) { require(SUCCEEDED(hr), reason + " (0x" + [&] { char b[16]; snprintf(b, sizeof b, "%08lx", hr); return std::string(b); }() + ")"); }

struct Unit { std::vector<uint8_t> bytes; uint64_t pts = 0; bool key = false; };
// The Microsoft H.264 encoder MFT (as decoder_prestart_smoke): CBR, no B-frames,
// low latency, SPS/PPS before the IDR. A textured picture that changes per frame.
std::vector<Unit> encode(uint32_t width, uint32_t height, unsigned count) {
  ComPtr<IMFTransform> mft;
  check(CoCreateInstance(CLSID_CMSH264EncoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mft)), "H.264 encoder MFT");
  ComPtr<ICodecAPI> codec; mft.As(&codec);
  const auto set = [&](const GUID& key, ULONG value, bool boolean = false) {
    if (!codec) return; VARIANT v; VariantInit(&v); v.vt = VARTYPE(boolean ? VT_BOOL : VT_UI4);
    if (boolean) v.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE; else v.ulVal = value;
    codec->SetValue(&key, &v);
  };
  set(CODECAPI_AVLowLatencyMode, 1, true); set(CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_CBR);
  set(CODECAPI_AVEncMPVDefaultBPictureCount, 0); set(CODECAPI_AVEncMPVGOPSize, 3600);
  ComPtr<IMFMediaType> output; check(MFCreateMediaType(&output), "Output type");
  output->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); output->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
  output->SetUINT32(MF_MT_AVG_BITRATE, std::max<uint32_t>(2000000, width * height * 4)); MFSetAttributeSize(output.Get(), MF_MT_FRAME_SIZE, width, height);
  MFSetAttributeRatio(output.Get(), MF_MT_FRAME_RATE, 60, 1); MFSetAttributeRatio(output.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
  output->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive); output->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Main);
  check(mft->SetOutputType(0, output.Get(), 0), "Encoder output type");
  ComPtr<IMFMediaType> input; check(MFCreateMediaType(&input), "Input type");
  input->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); input->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
  MFSetAttributeSize(input.Get(), MF_MT_FRAME_SIZE, width, height); MFSetAttributeRatio(input.Get(), MF_MT_FRAME_RATE, 60, 1);
  MFSetAttributeRatio(input.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1); input->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
  check(mft->SetInputType(0, input.Get(), 0), "Encoder input type");
  check(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0), "Encoder begin");
  check(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0), "Encoder start");
  const auto nal = [](const std::vector<uint8_t>& b, uint8_t type) { for (size_t i = 0; i + 3 < b.size(); ++i) if (!b[i] && !b[i + 1] && b[i + 2] == 1 && (b[i + 3] & 31) == type) return true; return false; };
  std::vector<uint8_t> headers;
  std::vector<Unit> units;
  for (unsigned n = 0; n < count; ++n) {
    std::vector<uint8_t> nv12(size_t(width) * height * 3 / 2);
    for (uint32_t y = 0; y < height; ++y) for (uint32_t x = 0; x < width; ++x) nv12[size_t(y) * width + x] = uint8_t(30 + ((x * 7 + y * 3 + n * 11) ^ (x * y + n)) % 64);
    for (size_t i = size_t(width) * height; i < nv12.size(); ++i) nv12[i] = uint8_t(96 + (i * 5 + n) % 64);
    if (!n) set(CODECAPI_AVEncVideoForceKeyFrame, 1);
    ComPtr<IMFMediaBuffer> buffer; check(MFCreateMemoryBuffer(DWORD(nv12.size()), &buffer), "Raw buffer");
    BYTE* target = nullptr; check(buffer->Lock(&target, nullptr, nullptr), "Lock raw"); std::memcpy(target, nv12.data(), nv12.size()); buffer->Unlock(); buffer->SetCurrentLength(DWORD(nv12.size()));
    ComPtr<IMFSample> sample; check(MFCreateSample(&sample), "Raw sample"); sample->AddBuffer(buffer.Get());
    const uint64_t pts = 1000 + uint64_t(n) * 16667;
    sample->SetSampleTime(LONGLONG(pts) * 10); sample->SetSampleDuration(166667);
    check(mft->ProcessInput(0, sample.Get(), 0), "Encode input");
    Unit unit; unit.pts = pts;
    for (;;) {
      MFT_OUTPUT_STREAM_INFO info{}; check(mft->GetOutputStreamInfo(0, &info), "Encoder output info");
      ComPtr<IMFSample> out; ComPtr<IMFMediaBuffer> memory;
      check(MFCreateSample(&out), "Encoded sample"); check(MFCreateMemoryBuffer(std::max<DWORD>(info.cbSize, 8 * 1024 * 1024), &memory), "Encoded buffer"); out->AddBuffer(memory.Get());
      MFT_OUTPUT_DATA_BUFFER data{}; data.pSample = out.Get(); DWORD status = 0;
      const HRESULT hr = mft->ProcessOutput(0, 1, &data, &status);
      if (data.pEvents) data.pEvents->Release();
      if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) break;
      check(hr, "Encode output");
      ComPtr<IMFMediaBuffer> bytes; check(out->ConvertToContiguousBuffer(&bytes), "Encoded bytes");
      BYTE* p = nullptr; DWORD length = 0; check(bytes->Lock(&p, nullptr, &length), "Lock encoded"); unit.bytes.insert(unit.bytes.end(), p, p + length); bytes->Unlock();
    }
    require(!unit.bytes.empty(), "The low-latency encoder held a picture back");
    unit.key = nal(unit.bytes, 5);
    if (unit.key && !(nal(unit.bytes, 7) && nal(unit.bytes, 8))) {
      if (headers.empty()) {
        ComPtr<IMFMediaType> type; check(mft->GetOutputCurrentType(0, &type), "Encoder current type");
        UINT32 length = 0; check(type->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &length), "Sequence header size");
        headers.resize(length); check(type->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, headers.data(), length, &length), "Sequence header");
      }
      unit.bytes.insert(unit.bytes.begin(), headers.begin(), headers.end());
    }
    units.push_back(std::move(unit));
  }
  mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
  return units;
}
// The legacy single-output media-v1 envelope: kind 1, key flag, pts, payload.
std::vector<uint8_t> envelope(const uint8_t* bytes, size_t size, uint64_t pts, bool key) {
  std::vector<uint8_t> media(12 + size);
  media[0] = 1; media[1] = key ? 1 : 0; std::memcpy(media.data() + 4, &pts, 8);
  std::copy(bytes, bytes + size, media.begin() + 12);
  return media;
}
struct Registrar final : flutter::TextureRegistrar {
  std::mutex mutex; std::map<int64_t, flutter::TextureVariant*> textures; int64_t next = 0;
  int64_t RegisterTexture(flutter::TextureVariant* texture) override { std::lock_guard<std::mutex> lock(mutex); textures.emplace(++next, texture); return next; }
  std::atomic<int> hold_ms{0};  // the next announcement of a picture takes this long
  bool MarkTextureFrameAvailable(int64_t id) override {
    if (const int ms = hold_ms.exchange(0)) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    std::lock_guard<std::mutex> lock(mutex); return textures.count(id) != 0;
  }
  void UnregisterTexture(int64_t id, std::function<void()> callback) override { { std::lock_guard<std::mutex> lock(mutex); textures.erase(id); } if (callback) callback(); }
  bool UnregisterTexture(int64_t id) override { UnregisterTexture(id, {}); return true; }
};
int64_t integer(const flutter::EncodableMap& map, const char* key) {
  const auto it = map.find(V(key)); require(it != map.end(), std::string("Missing statistic ") + key);
  if (const auto* value = std::get_if<int64_t>(&it->second)) return *value;
  if (const auto* value = std::get_if<int32_t>(&it->second)) return *value;
  throw std::runtime_error("Statistic is not an integer");
}
bool flag(const flutter::EncodableMap& map, const char* key) {
  const auto it = map.find(V(key)); require(it != map.end() && std::holds_alternative<bool>(it->second), std::string("Missing flag ") + key); return std::get<bool>(it->second);
}
flutter::EncodableMap stats(multitap::RemoteMediaSession& owner, int64_t lease) { flutter::EncodableMap value; check(owner.Stats(lease, value), "Stats"); return value; }
void push(multitap::RemoteMediaSession& owner, int64_t lease, const std::vector<uint8_t>& bytes) {
  const auto end = Clock::now() + std::chrono::seconds(30);
  for (;;) {
    const HRESULT hr = owner.Push(lease, bytes);
    if (hr == S_OK) return;
    require(hr == multitap::kMediaQueueFull && Clock::now() < end, "Packet rejected");
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}
template <class F> bool until(F done, std::chrono::milliseconds limit = std::chrono::milliseconds(20000)) {
  const auto end = Clock::now() + limit;
  while (Clock::now() < end) { if (done()) return true; std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
  return done();
}

// A web page's coloured label: orange ground, white strokes, a blue line.
std::vector<uint8_t> label(uint32_t width, uint32_t height) {
  std::vector<uint8_t> rgba(size_t(width) * height * 4);
  for (uint32_t y = 0; y < height; ++y) for (uint32_t x = 0; x < width; ++x) {
    uint8_t* p = &rgba[(size_t(y) * width + x) * 4];
    const bool stroke = (x % 7 == 2 || y % 9 == 4) && (x / 32 + y / 32) % 2 == 0;
    const bool line = y % 64 == 50;
    if (stroke) { p[0] = 255; p[1] = 255; p[2] = 255; }
    else if (line) { p[0] = 52; p[1] = 92; p[2] = 160; }
    else { p[0] = 252; p[1] = 131; p[2] = 2; }
    p[3] = 255;
  }
  return rgba;
}

double number(const flutter::EncodableMap& map, const char* key) {
  const auto it = map.find(V(key)); require(it != map.end(), std::string("Missing statistic ") + key);
  if (const auto* value = std::get_if<double>(&it->second)) return *value;
  return double(integer(map, key));
}
// gpu-pipeline: a stream of video alone (no tiles), as a game sends it, pushed as fast as the
// engine takes it. Every picture is published, and the pictures at two points of the stream are
// the same whichever path decoded them: nothing is shown early, late or out of order.
// decode-path-v1: `timed` pictures had their packet-to-publication time measured, `delay_ms` each.
struct Piped { std::vector<uint8_t> middle, last; int64_t path = 0, pipelined = 0, decoded = 0, dropped = 0, timed = 0; bool hw = false; double decode_ms = 0, wait_ms = 0, wall_ms = 0, delay_ms = 0; };
Piped piped(const std::vector<Unit>& units, uint32_t width, uint32_t height, bool hardware) {
  Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
  if (hardware) {
    ComPtr<IDXGIFactory1> factory; check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "DXGI factory");
    ComPtr<IDXGIAdapter1> candidate;
    for (UINT i = 0; factory->EnumAdapters1(i, &candidate) != DXGI_ERROR_NOT_FOUND; ++i, candidate.Reset()) {
      DXGI_ADAPTER_DESC1 desc{}; candidate->GetDesc1(&desc);
      if (!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && desc.VendorId != 0x1414) { adapter = candidate; break; }
    }
    needCard(bool(adapter));
  }
  Registrar registrar; multitap::RemoteMediaSession owner(&registrar, {}, adapter);
  int64_t lease = 1, texture = -1;
  check(owner.Start(lease, width, height, false, texture, {}, hardware), "Start");
  Piped result;
  const auto snapshot = [&](size_t count, std::vector<uint8_t>& out) {
    require(until([&] { return integer(stats(owner, lease), "decodedFrames") >= int64_t(count); }), "Pictures did not all arrive");
    int64_t at = 0; uint64_t serial = 0;
    const auto latest = owner.Latest(at, serial);
    require(latest && latest->width == width && latest->height == height && latest->rgba.size() == size_t(width) * height * 4, "Published picture readback");
    out = latest->rgba;
  };
  push(owner, lease, envelope(units[0].bytes.data(), units[0].bytes.size(), units[0].pts, true));
  require(until([&] { return integer(stats(owner, lease), "decodedFrames") >= 1; }), "First picture");
  const auto before = stats(owner, lease);
  const auto began = Clock::now();
  const size_t half = units.size() / 2;
  for (size_t i = 1; i < half; ++i) push(owner, lease, envelope(units[i].bytes.data(), units[i].bytes.size(), units[i].pts, false));
  snapshot(half, result.middle);
  for (size_t i = half; i < units.size(); ++i) push(owner, lease, envelope(units[i].bytes.data(), units[i].bytes.size(), units[i].pts, false));
  snapshot(units.size(), result.last);
  result.wall_ms = std::chrono::duration<double, std::milli>(Clock::now() - began).count();
  const auto after = stats(owner, lease);
  const double calls = double(integer(after, "decodeCalls") - integer(before, "decodeCalls"));
  result.path = integer(after, "texturePath"); result.hw = flag(after, "hardwareDecode");
  result.pipelined = integer(after, "gpuPipelinedFrames"); result.decoded = integer(after, "decodedFrames"); result.dropped = integer(after, "gpuDroppedFrames");
  result.decode_ms = calls > 0 ? (number(after, "decodeTotalMs") - number(before, "decodeTotalMs")) / calls : 0;
  result.wait_ms = calls > 0 ? (number(after, "gpuWaitTotalMs") - number(before, "gpuWaitTotalMs")) / calls : 0;
  require(result.decoded == int64_t(units.size()) && !result.dropped, "A picture of the stream was lost");
  // Every picture is timed once, whichever path decoded it; a picture cannot be ready sooner than it was decoded.
  result.timed = integer(after, "publishDelayFrames"); result.delay_ms = result.timed > 0 ? number(after, "publishDelayTotalMs") / double(result.timed) : 0;
  require(result.timed == result.decoded, "A picture's time to publication was not measured, or measured twice");
  require(result.delay_ms > 0 && result.delay_ms < result.wall_ms, "The time to publication is not a time of this run");
  return result;
}
// Flutter's take, as its raster thread makes it: one picture, released at once.
bool take(Registrar& registrar) {
  flutter::TextureVariant* texture = nullptr;
  { std::lock_guard<std::mutex> lock(registrar.mutex); if (!registrar.textures.empty()) texture = registrar.textures.begin()->second; }
  if (!texture) return false;
  if (auto* pixels = std::get_if<flutter::PixelBufferTexture>(texture)) {
    if (const auto* buffer = pixels->CopyPixelBuffer(0, 0)) { if (buffer->release_callback) buffer->release_callback(buffer->release_context); return true; }
  } else if (auto* surface = std::get_if<flutter::GpuSurfaceTexture>(texture)) {
    if (const auto* descriptor = surface->ObtainDescriptor(0, 0)) { if (descriptor->release_callback) descriptor->release_callback(descriptor->release_context); return true; }
  }
  return false;
}
// texture-pacing: a burst of pictures (what a radio pause leaves) against a screen of a given
// rate. What the screen can catch up on within kCatchUpMs is shown, picture by picture; more
// than that drops the oldest; and a queue that does not empty goes to the newest.
void presenting() {
  const uint32_t width = 640, height = 360;
  const auto units = encode(width, height, 40);
  struct Case { int64_t hz; size_t depth; };
  for (const Case c : {Case{60, 2}, Case{144, 2}, Case{180, 3}, Case{240, 4}}) {
    require(multitap::RemoteEngine::PresentDepth(c.hz) == c.depth, "The depth for a screen rate is not what the rule says");
    multitap::RemoteEngine::test_refresh_hz = c.hz;
    struct Reset { ~Reset() { multitap::RemoteEngine::test_refresh_hz = 0; } } reset;
    Registrar registrar; multitap::RemoteMediaSession owner(&registrar, {}, nullptr);
    int64_t lease = 1, texture = -1;
    check(owner.Start(lease, width, height, false, texture, {}, false), "Start");
    size_t sent = 0;
    const auto burst = [&](size_t count) {
      for (size_t i = 0; i < count; ++i, ++sent) push(owner, lease, envelope(units[sent].bytes.data(), units[sent].bytes.size(), units[sent].pts, sent == 0));
      require(until([&] { return integer(stats(owner, lease), "decodedFrames") >= int64_t(sent); }), "Burst not decoded");
    };
    const auto counts = [&] { const auto s = stats(owner, lease); return std::pair<int64_t, int64_t>{integer(s, "textureFrames"), integer(s, "skippedDecodedFrames")}; };
    // show-rate-v1: why a picture was never shown, and how often takes followed a take that left one waiting.
    struct Shown { int64_t depth, backlog, stale, takes, intervals; double ms; };
    const auto shown = [&] { const auto s = stats(owner, lease); return Shown{integer(s, "presentLostDepth"), integer(s, "presentLostBacklog"), integer(s, "presentLostStale"), integer(s, "backlogTakes"), integer(s, "backlogIntervals"), number(s, "backlogIntervalMs")}; };
    const auto start = shown(); const auto startCounts = counts();
    // The first picture, taken: nothing waits.
    burst(1); require(take(registrar), "First take");
    require(integer(stats(owner, lease), "presentDepth") == int64_t(c.depth), "The engine did not take the screen's depth");
    // A burst exactly as deep as the screen allows: every picture is shown, one a take.
    auto before = counts(); burst(c.depth);
    const auto took = Clock::now();
    for (size_t i = 0; i < c.depth; ++i) require(take(registrar), "Take of a burst");
    // A take is timed when it follows the one before within 50 ms; a machine that held this loop up that long times fewer.
    const bool prompt = Clock::now() - took < std::chrono::milliseconds(40);
    auto after = counts();
    require(after.first - before.first == int64_t(c.depth) && after.second == before.second, "A burst the screen can catch up on lost a picture");
    // All but the last of those takes left a picture waiting, and each take after such a one is timed.
    auto told = shown();
    require(told.takes - start.takes == int64_t(c.depth - 1) && told.intervals - start.intervals <= int64_t(c.depth - 1), "Takes that left a picture waiting were not counted");
    require(!prompt || told.intervals - start.intervals == int64_t(c.depth - 1), "Takes that followed one which left a picture waiting were not timed");
    require(told.ms - start.ms < 50.0 * double(c.depth - 1) && (!prompt || told.ms > start.ms), "The time between takes under a backlog is not a time of this run");
    require(told.depth == start.depth && told.backlog == start.backlog && told.stale == start.stale, "A picture was counted as lost though all were shown");
    // Two more than that: the two oldest are dropped, the rest shown.
    before = counts(); burst(c.depth + 2);
    for (size_t i = 0; i < c.depth; ++i) require(take(registrar), "Take of a long burst");
    after = counts();
    require(after.first - before.first == int64_t(c.depth) && after.second - before.second == 2, "A burst deeper than the screen allows was not cut to its newest pictures");
    require(shown().depth - told.depth == 2 && shown().backlog == told.backlog && shown().stale == told.stale, "Pictures a full queue dropped were not counted as such");
    // A queue that never empties (a picture arrives for every one taken, with the queue full):
    // nothing is dropped while it could still empty. Then a take that comes later than the next
    // refresh, after depth - 1 takes in a row that left pictures waiting: the presenter is behind
    // and gets the newest, so the wait cannot grow (present-pace-v1: only a late take does that).
    for (size_t i = 0; i <= c.depth; ++i) take(registrar);  // whatever still waits, so the queue starts empty
    before = counts(); burst(c.depth);
    const auto stood = Clock::now();
    for (size_t i = 0; i + 1 < c.depth; ++i) { require(take(registrar), "Take under a standing backlog"); burst(1); }
    const auto standing = counts();
    // A machine that held this loop up for 0.2 s would have its queue cut for standing that long.
    const bool brisk = Clock::now() - stood < std::chrono::milliseconds(200);
    require(!brisk || standing.second == before.second, "A queue that could still empty was cut");
    std::this_thread::sleep_for(std::chrono::milliseconds(30));  // more than 1.5 refreshes of every screen here
    require(take(registrar), "The late take that cuts a standing backlog");
    after = counts();
    require(!brisk || after.second - standing.second == int64_t(c.depth - 1), "A late take did not cut a standing backlog to its newest picture");
    require(!brisk || (shown().backlog - told.backlog == int64_t(c.depth - 1) && shown().stale == told.stale), "Pictures a standing backlog dropped were not counted as such");
    // A take that comes 50 ms or more after one that left a picture waiting is a pause, not a rate.
    told = shown(); burst(2); require(take(registrar), "Take before a pause");
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    require(take(registrar), "Take after a pause");
    require(shown().takes - told.takes == 1 && shown().intervals == told.intervals && shown().ms == told.ms, "A pause was counted as a drawing rate");
    // Two pictures that waited more than 0.1 s: the older one is too old to show.
    told = shown(); burst(2);
    std::this_thread::sleep_for(std::chrono::milliseconds(130));
    require(take(registrar), "Take of an old picture");
    require(shown().stale - told.stale == 1 && shown().depth == told.depth && shown().backlog == told.backlog, "A picture that waited too long was not counted as such");
    // Every skipped picture has exactly one of the three reasons (no lossless republish in this stream).
    const auto end = shown(); const auto ended = stats(owner, lease);
    require((end.depth - start.depth) + (end.backlog - start.backlog) + (end.stale - start.stale) == counts().second - startCounts.second, "The reasons do not add up to the skipped pictures");
    require(integer(ended, "republishedFrames") == 0 && integer(ended, "presentReplaced") == 0, "A republish was counted in a stream without lossless tiles");
    std::cout << "{\"case\":\"presenting\",\"screenHz\":" << c.hz << ",\"depth\":" << c.depth << ",\"burstShownWhole\":true,\"longBurstCut\":2,\"standingBacklogCut\":" << (after.second - before.second) << "}" << std::endl;
  }
}
// present-pace-v1 on a model clock: the queue as RemoteEngine keeps it (Publish, TakeForFlutter) with pictures that
// come at `fps` with jitter and bunches, and a presenter that takes at most one picture a refresh when asked
// (`slow`: only every second refresh; `miss`: the share of refreshes it misses at random). The screen refreshes
// `hz` times a second and the engine knows that rate as a whole number, as CompositionRefreshHz gives it.
// `before` is the rule before present-pace-v1.
struct Paced { uint64_t lost = 0, shown = 0; double wait_ms = 0; double lostShare() const { return double(lost) / double(lost + shown); } double wait() const { return wait_ms / double(shown); } };
Paced presented(const std::vector<double>& came, double hz, bool slow, bool before, double from_ms = 0, double miss = 0) {
  using Engine = multitap::RemoteEngine;
  const int64_t known = std::llround(hz);
  const double refresh = 1000.0 / hz, step = slow ? 2 * refresh : refresh; const size_t depth = Engine::PresentDepth(known);
  // The model's clock in the engine's type; one second in, so that no arrival is the "nothing yet" time.
  const auto clock = [](double ms) { return std::chrono::steady_clock::time_point{} + std::chrono::microseconds(int64_t((ms + 1000) * 1000)); };
  uint32_t seed = 99; const auto random = [&] { seed = seed * 1664525u + 1013904223u; return double(seed) / 4294967296.0; };
  std::deque<double> pending; uint32_t backlog = 0; double standing = -1, last = -1, at = 0; size_t next = 0; Paced result; Engine::ArrivalPace arrival;
  for (;;) {
    while (next < came.size() && came[next] <= at) { arrival.Came(clock(came[next])); while (pending.size() >= depth) { pending.pop_front(); if (at >= from_ms) ++result.lost; } pending.push_back(came[next++]); }
    if (pending.empty()) { if (next >= came.size()) break; at = std::ceil(came[next] / step) * step; continue; }
    if (miss > 0 && random() < miss) { at = (std::floor(at / step + 1e-9) + 1) * step; continue; }
    const bool cut = before ? pending.size() > 1 && (backlog + 1 >= depth || at - pending.front() > 100)
        : Engine::ChooseTakeCut(pending.size(), backlog, depth, last >= 0 ? at - last : 0, 1000.0 / double(known), standing >= 0 ? at - standing : 0, at - pending.front(), arrival.ms) != Engine::TakeCut::kNone;
    if (cut) { if (at >= from_ms) result.lost += pending.size() - 1; pending.erase(pending.begin(), pending.end() - 1); }
    if (at >= from_ms) { result.wait_ms += at - pending.front(); ++result.shown; }
    pending.pop_front(); last = at;
    if (pending.empty()) { backlog = 0; standing = -1; } else { ++backlog; if (standing < 0) standing = at; }
    at = (std::floor(at / step + 1e-9) + 1) * step;
  }
  return result;
}
std::vector<double> arriving(double fps, double seconds, double jitter_ms, double bunch_share, double bunch_ms) {
  uint32_t seed = 7; const auto random = [&] { seed = seed * 1664525u + 1013904223u; return double(seed) / 4294967296.0; };
  std::vector<double> came; double t = 0, previous = 0;
  while (t < seconds * 1000) {
    t += 1000 / fps; double at = t + (random() - 0.5) * 2 * jitter_ms; if (random() < bunch_share) at += random() * bunch_ms;
    at = std::max(at, previous + 0.05); previous = at; came.push_back(at);
  }
  return came;
}
void presentingPace() {
  using Engine = multitap::RemoteEngine; using Cut = Engine::TakeCut;
  // The rule itself (waiting, backlog, depth, gap, refresh, stood, oldest).
  const double r = 1000.0 / 60;
  require(Engine::ChooseTakeCut(1, 5, 2, 500, r, 500, 500) == Cut::kNone, "One waiting picture must always be shown");
  require(Engine::ChooseTakeCut(2, 1, 2, r, r, 2 * r, 2 * r) == Cut::kNone, "A queue that stands while takes come on time was cut");
  require(Engine::ChooseTakeCut(2, 1, 2, 1.4 * r, r, 2 * r, 2 * r) == Cut::kNone && Engine::ChooseTakeCut(2, 1, 2, 1.6 * r, r, 2 * r, 2 * r) == Cut::kBehind, "A take is late after one and a half refreshes");
  require(Engine::ChooseTakeCut(3, 1, 3, 2 * r, r, 2 * r, 2 * r) == Cut::kNone && Engine::ChooseTakeCut(3, 2, 3, 2 * r, r, 3 * r, 3 * r) == Cut::kBehind, "A deeper queue is cut by a late take only after depth - 1 takes that left a picture waiting");
  require(Engine::ChooseTakeCut(2, 0, 2, 9 * r, r, 0, 20) == Cut::kNone, "Two pictures after an empty queue must be shown one after the other, however late the take");
  require(Engine::ChooseTakeCut(2, 1, 2, r, 0, r, r) == Cut::kBehind, "An unknown refresh rate must keep the rule before present-pace-v1");
  require(Engine::ChooseTakeCut(2, 14, 2, r, r, 249, 20) == Cut::kNone && Engine::ChooseTakeCut(2, 15, 2, r, r, 250, 20) == Cut::kStood, "A queue is cut after standing a quarter of a second, not before");
  require(Engine::ChooseTakeCut(2, 0, 2, 0, r, 0, 100) == Cut::kNone && Engine::ChooseTakeCut(2, 0, 2, 0, r, 0, 101) == Cut::kStale, "A picture is too old after 0.1 s");
  // Pictures that come faster than the screen refreshes: no take can show them all, on time or not.
  require(Engine::ChooseTakeCut(2, 1, 2, r, r, 2 * r, 2 * r, 0.99 * r) == Cut::kNone && Engine::ChooseTakeCut(2, 1, 2, r, r, 2 * r, 2 * r, 0.98 * r) == Cut::kBehind, "A stream is faster than the screen from 1.5% on");
  require(Engine::ChooseTakeCut(2, 0, 2, r, r, 0, r, 0.5 * r) == Cut::kNone && Engine::ChooseTakeCut(3, 1, 3, r, r, r, r, 0.5 * r) == Cut::kNone, "A faster stream is cut only after depth - 1 takes that left a picture waiting");
  require(Engine::ChooseTakeCut(2, 1, 2, r, r, 2 * r, 2 * r, 0) == Cut::kNone, "A rate that was not measured yet counted as faster");
  {
    // The measure: whole windows, the mean over what came in them; a pause makes a window slow, not fast.
    Engine::ArrivalPace pace; const auto t0 = std::chrono::steady_clock::time_point{} + std::chrono::seconds(10);
    const auto at = [&](double ms) { return t0 + std::chrono::microseconds(int64_t(ms * 1000)); };
    for (int i = 0; i < 239; ++i) pace.Came(at(i * 1000.0 / 60));
    require(pace.ms == 0, "A rate was named before a whole window");
    for (int i = 239; i <= 241; ++i) pace.Came(at(i * 1000.0 / 60));
    require(std::abs(pace.ms - 1000.0 / 60) < 0.01, "Sixty pictures a second were not measured as that");
    pace.Came(at(241 * 1000.0 / 60 + 9000)); require(pace.ms > 4000, "A window with a pause in it was not slow");
    for (int i = 1; i <= 500; ++i) pace.Came(at(241 * 1000.0 / 60 + 9000 + i * 1000.0 / 120));
    require(std::abs(pace.ms - 1000.0 / 120) < 0.01, "The rate after a pause was not measured");
    Engine::ArrivalPace quick; for (int i = 0; i <= 40; ++i) quick.Came(at(i * 10.0), std::chrono::milliseconds(300));
    require(std::abs(quick.ms - 10) < 0.01, "A test's shorter window was not used");
  }
  // A stream as fast as the screen, a presenter that takes at every refresh, a few ms of jitter: the pictures fall on
  // either side of a refresh at random. The rule before dropped one and repeated another each time; now they wait a refresh.
  struct Even { double fps; int64_t hz; double jitter, share, bunch; };
  for (const Even c : {Even{60.03, 60, 4, 0, 0}, Even{144.05, 144, 4, 0, 0}, Even{180.07, 180, 4, 0, 0}, Even{240.1, 240, 4, 0, 0}, Even{144, 180, 1, 0.3, 14}, Even{120, 144, 1, 0.15, 9}}) {
    const auto came = arriving(c.fps, 300, c.jitter, c.share, c.bunch);
    const Paced old = presented(came, double(c.hz), false, true), now = presented(came, double(c.hz), false, false);
    require(old.lostShare() > 0.025, "The model does not show the loss of the rule before");
    require(now.lostShare() < 0.01 && now.lostShare() * 4 < old.lostShare(), "Pictures of an uneven stream are still dropped by a presenter that keeps the screen's pace");
    require(now.wait() < old.wait() + 1000.0 / double(c.hz), "Waiting pictures cost more than one refresh of delay");
    std::cout << "{\"case\":\"presentingPace\",\"fps\":" << c.fps << ",\"screenHz\":" << c.hz << ",\"lostBeforePct\":" << old.lostShare() * 100 << ",\"lostPct\":" << now.lostShare() * 100 << ",\"waitBeforeMs\":" << old.wait() << ",\"waitMs\":" << now.wait() << "}" << std::endl;
  }
  // A presenter that draws at only every second refresh cannot show them all: it is cut as before, and waits no longer.
  for (const Even c : {Even{144, 180, 1, 0, 0}, Even{60, 60, 1, 0, 0}, Even{240, 240, 1, 0, 0}}) {
    const auto came = arriving(c.fps, 300, c.jitter, c.share, c.bunch);
    const Paced old = presented(came, double(c.hz), true, true), now = presented(came, double(c.hz), true, false);
    require(now.wait() < old.wait() + 1.0 && now.lostShare() < old.lostShare() + 0.01, "A presenter that is behind waits longer or loses more than before");
    std::cout << "{\"case\":\"presentingPace\",\"slow\":true,\"fps\":" << c.fps << ",\"screenHz\":" << c.hz << ",\"lostBeforePct\":" << old.lostShare() * 100 << ",\"lostPct\":" << now.lostShare() * 100 << ",\"waitBeforeMs\":" << old.wait() << ",\"waitMs\":" << now.wait() << "}" << std::endl;
  }
  // A presenter that misses a refresh only now and then: the pictures of the refreshes it kept are not thrown away with it.
  struct Missing { double fps; int64_t hz; double miss; };
  for (const Missing c : {Missing{144, 144, 0.02}, Missing{144, 144, 0.13}, Missing{60, 60, 0.05}}) {
    const auto came = arriving(c.fps, 300, 1, 0, 0);
    const Paced old = presented(came, double(c.hz), false, true, 0, c.miss), now = presented(came, double(c.hz), false, false, 0, c.miss);
    require(now.lostShare() < old.lostShare() * 0.75, "A presenter that is late now and then loses as many pictures as before");
    require(now.wait() < old.wait() + 1000.0 / double(c.hz), "A presenter that is late now and then waits more than one refresh longer");
    std::cout << "{\"case\":\"presentingPace\",\"missPct\":" << c.miss * 100 << ",\"fps\":" << c.fps << ",\"screenHz\":" << c.hz << ",\"lostBeforePct\":" << old.lostShare() * 100 << ",\"lostPct\":" << now.lostShare() * 100 << ",\"waitBeforeMs\":" << old.wait() << ",\"waitMs\":" << now.wait() << "}" << std::endl;
  }
  // A stream faster than the screen (60 pictures a second on a 50 Hz screen, or in a Remote Desktop session's 32):
  // the screen cannot show them all, and a queue that never empties would delay every picture. After the first
  // window it is cut as before present-pace-v1; a screen a hair slower than the stream (59.94 Hz) is not such a one.
  struct Faster { double fps, hz; };
  for (const Faster c : {Faster{60, 50}, Faster{60, 48}, Faster{120, 100}, Faster{63, 60}, Faster{60, 32}}) {
    const auto came = arriving(c.fps, 300, 1, 0, 0);
    const Paced old = presented(came, c.hz, false, true, 5000), now = presented(came, c.hz, false, false, 5000);
    require(now.wait() < old.wait() + 0.5, "Pictures of a stream faster than the screen wait longer than before");
    require(now.lostShare() < old.lostShare() + 0.002, "A stream faster than the screen loses more pictures than it must");
    std::cout << "{\"case\":\"presentingPace\",\"faster\":true,\"fps\":" << c.fps << ",\"screenHz\":" << c.hz << ",\"lostBeforePct\":" << old.lostShare() * 100 << ",\"lostPct\":" << now.lostShare() * 100 << ",\"waitBeforeMs\":" << old.wait() << ",\"waitMs\":" << now.wait() << "}" << std::endl;
  }
  {
    const auto came = arriving(60, 300, 4, 0, 0);
    const Paced old = presented(came, 59.94, false, true), now = presented(came, 59.94, false, false);
    require(old.lostShare() > 0.02 && now.lostShare() < 0.005, "A screen a hair slower than the stream was treated as one that cannot show it");
    std::cout << "{\"case\":\"presentingPace\",\"fps\":60,\"screenHz\":59.94,\"lostBeforePct\":" << old.lostShare() * 100 << ",\"lostPct\":" << now.lostShare() * 100 << ",\"waitBeforeMs\":" << old.wait() << ",\"waitMs\":" << now.wait() << "}" << std::endl;
  }
  // Pictures exactly at the screen's pace with one doubled: the waiting picture never finds a refresh without a
  // picture, so after a quarter of a second it is skipped once, and the delay is gone.
  {
    std::vector<double> came; for (int i = 0; i < 240; ++i) { came.push_back((i + 0.5) * r); if (i == 60) came.push_back((i + 0.5) * r + 0.1); }
    const Paced whole = presented(came, 60, false, false), late = presented(came, 60, false, false, 61 * r + 300);
    require(whole.lost == 1, "A queue that stood a quarter of a second was not cut exactly once");
    require(late.lost == 0 && late.wait() < r, "The delay of a standing queue did not end");
  }
  // The engine itself, on a slow screen so that this loop's own timing stays inside one refresh (20 Hz: a take is late after 75 ms).
  const uint32_t width = 640, height = 360;
  const auto units = encode(width, height, 96);
  multitap::RemoteEngine::test_refresh_hz = 20;
  struct Reset { ~Reset() { multitap::RemoteEngine::test_refresh_hz = 0; multitap::RemoteEngine::test_arrival_window_ms = 0; } } reset;
  const auto millis = [](Clock::duration time) { return std::chrono::duration<double, std::milli>(time).count(); };
  // One run: a queue that stands under takes that come on time. `quick`: the pictures before it came faster than the
  // screen refreshes (the measure's window is 0.3 s here), so the queue is cut at the first take that may cut it.
  struct Lost { int64_t backlog = 0, stood = 0, other = 0; };
  struct Stood { bool inPace = false, cut = false; size_t takes = 0; double widest_ms = 0, measured_ms = 0, standing_ms = 0, came_ms = 0; Lost lost; };
  const auto standing = [&](bool quick) {
    multitap::RemoteEngine::test_arrival_window_ms = quick ? 300 : 0;
    Registrar registrar; multitap::RemoteMediaSession owner(&registrar, {}, nullptr);
    int64_t lease = 1, texture = -1;
    check(owner.Start(lease, width, height, false, texture, {}, false), "Start");
    size_t sent = 0;
    const auto burst = [&](size_t count) {
      for (size_t i = 0; i < count; ++i, ++sent) push(owner, lease, envelope(units[sent].bytes.data(), units[sent].bytes.size(), units[sent].pts, sent == 0));
      require(until([&] { return integer(stats(owner, lease), "decodedFrames") >= int64_t(sent); }), "Burst not decoded");
    };
    const auto lost = [&] { const auto s = stats(owner, lease); return Lost{integer(s, "presentLostBacklog"), integer(s, "presentLostStood"), integer(s, "presentLostDepth") + integer(s, "presentLostStale")}; };
    Stood result;
    burst(1); require(take(registrar), "First take");
    if (quick) {
      // A picture every 25 ms or so, each taken at once, for longer than the window: about twice the screen's 20 a second.
      const auto began = Clock::now(); size_t came = 0;
      while (Clock::now() - began < std::chrono::milliseconds(450) && sent + 40 < units.size()) { burst(1); ++came; require(take(registrar), "Take of a quick picture"); std::this_thread::sleep_for(std::chrono::milliseconds(8)); }
      result.came_ms = millis(Clock::now() - began) / double(std::max<size_t>(came, 1));
    }
    const Lost start = lost();
    burst(2);
    const auto first = Clock::now(); require(take(registrar), "The take that leaves a picture waiting");
    auto taken = Clock::now(), previous = first; const auto firstDone = taken;
    Clock::duration widest{};
    while (!result.cut && sent + 1 < units.size()) {
      burst(1); std::this_thread::sleep_for(std::chrono::milliseconds(12));
      const auto before = Clock::now(); require(take(registrar), "Take under a standing queue"); taken = Clock::now(); ++result.takes;
      widest = std::max(widest, taken - previous); previous = before;
      const Lost now = lost();
      result.cut = now.backlog != start.backlog;
      if (result.cut) { result.standing_ms = millis(before - firstDone); result.measured_ms = millis(taken - first); result.lost = {now.backlog - start.backlog, now.stood - start.stood, now.other - start.other}; }
    }
    result.widest_ms = millis(widest);
    // Only a loop that stayed inside the screen's pace and the 0.1 s limit says something about the rule; a quick
    // run also needs its pictures to have come clearly faster than the screen's 50 ms.
    result.inPace = widest < std::chrono::milliseconds(45) && (!quick || (result.came_ms > 0 && result.came_ms < 40));
    return result;
  };
  // A busy machine can hold this loop longer than the pace it tests: the run is repeated, and a machine that never
  // kept the pace is reported as not measured (the summary line counts them), not as passed.
  const auto measured = [&](bool quick) { Stood attempt; int tries = 0; for (; tries < 5 && !attempt.inPace; ++tries) attempt = standing(quick); return std::pair<Stood, int>{attempt, tries}; };
  const auto [slow, slowTries] = measured(false);
  if (slow.inPace) {
    require(slow.cut, "A queue that stood for a quarter of a second under takes on time was never cut");
    require(slow.measured_ms >= double(multitap::RemoteEngine::kStandHold.count()), "A queue that stood under takes on time was cut before a quarter of a second");
    require(slow.standing_ms < double(multitap::RemoteEngine::kStandHold.count()) + 2 * slow.widest_ms, "A standing queue was cut later than a quarter of a second");
    require(slow.lost.backlog == 1 && slow.lost.stood == 1 && slow.lost.other == 0, "The cut of a standing queue was not one picture counted as a queue that stood");
  } else ++notMeasured;
  std::cout << "{\"case\":\"presentingPace\",\"engine\":true,\"inPace\":" << (slow.inPace ? "true" : "false") << ",\"runs\":" << slowTries << ",\"takes\":" << slow.takes << ",\"widestTakeGapMs\":" << slow.widest_ms
            << ",\"cutAfterMs\":" << slow.measured_ms << "}" << std::endl;
  const auto [fast, fastTries] = measured(true);
  if (fast.inPace) {
    require(fast.cut && fast.takes == 1, "A queue under pictures that come faster than the screen was not cut at the first take that may cut it");
    require(fast.lost.backlog == 1 && fast.lost.stood == 0 && fast.lost.other == 0, "The cut under a stream faster than the screen was not one picture, or was counted as a queue that stood");
  } else ++notMeasured;
  std::cout << "{\"case\":\"presentingPace\",\"engine\":true,\"fasterStream\":true,\"inPace\":" << (fast.inPace ? "true" : "false") << ",\"runs\":" << fastTries << ",\"pictureEveryMs\":" << fast.came_ms
            << ",\"takes\":" << fast.takes << ",\"cutAfterMs\":" << fast.measured_ms << "}" << std::endl;
}
// The same stream at a game's pace (one picture every 1/120 s): how long after its packet
// each picture is published. A picture held back must come out when the GPU finishes it,
// not when the next packet happens to arrive.
struct Pace { double median = 0, p95 = 0, worst = 0, decode_ms = 0; int64_t pipelined = 0; };
Pace paced(const std::vector<Unit>& units, uint32_t width, uint32_t height, bool pipelineOn) {
  multitap::RemoteEngine::test_no_gpu_pipeline = !pipelineOn;
  struct Reset { ~Reset() { multitap::RemoteEngine::test_no_gpu_pipeline = false; } } reset;
  Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
  ComPtr<IDXGIFactory1> factory; check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "DXGI factory");
  ComPtr<IDXGIAdapter1> candidate;
  for (UINT i = 0; factory->EnumAdapters1(i, &candidate) != DXGI_ERROR_NOT_FOUND; ++i, candidate.Reset()) {
    DXGI_ADAPTER_DESC1 desc{}; candidate->GetDesc1(&desc);
    if (!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && desc.VendorId != 0x1414) { adapter = candidate; break; }
  }
  needCard(bool(adapter));
  Registrar registrar; multitap::RemoteMediaSession owner(&registrar, {}, adapter);
  int64_t lease = 1, texture = -1;
  check(owner.Start(lease, width, height, false, texture, {}, true), "Start");
  push(owner, lease, envelope(units[0].bytes.data(), units[0].bytes.size(), units[0].pts, true));
  require(until([&] { return integer(stats(owner, lease), "decodedFrames") >= 1; }), "First picture");
  const auto before = stats(owner, lease);
  std::vector<double> waits;
  const auto began = Clock::now();
  for (size_t i = 1; i < units.size(); ++i) {
    const auto due = began + std::chrono::microseconds(8333 * int64_t(i));
    while (Clock::now() < due) std::this_thread::yield();
    const auto sent = Clock::now();
    push(owner, lease, envelope(units[i].bytes.data(), units[i].bytes.size(), units[i].pts, false));
    const auto limit = sent + std::chrono::milliseconds(500);
    while (integer(stats(owner, lease), "decodedFrames") < int64_t(i + 1)) { require(Clock::now() < limit, "A picture was not published within 0.5 s of its packet"); std::this_thread::yield(); }
    waits.push_back(std::chrono::duration<double, std::milli>(Clock::now() - sent).count());
  }
  const auto after = stats(owner, lease);
  std::sort(waits.begin(), waits.end());
  Pace pace; pace.median = waits[waits.size() / 2]; pace.p95 = waits[waits.size() * 95 / 100]; pace.worst = waits.back();
  const double calls = double(integer(after, "decodeCalls") - integer(before, "decodeCalls"));
  pace.decode_ms = calls > 0 ? (number(after, "decodeTotalMs") - number(before, "decodeTotalMs")) / calls : 0;
  pace.pipelined = integer(after, "gpuPipelinedFrames");
  return pace;
}
void pacing(uint32_t width, uint32_t height) {
  const auto units = encode(width, height, 240);
  const Pace waited = paced(units, width, height, false), piped = paced(units, width, height, true);
  char text[520];
  std::snprintf(text, sizeof(text), "{\"size\":\"%ux%u\",\"case\":\"pacing\",\"pictures\":%zu,\"waitEach\":{\"medianMs\":%.2f,\"p95Ms\":%.2f,\"worstMs\":%.2f,\"decodeMs\":%.2f},\"pipeline\":{\"medianMs\":%.2f,\"p95Ms\":%.2f,\"worstMs\":%.2f,\"decodeMs\":%.2f,\"pipelined\":%lld}}",
                width, height, units.size(), waited.median, waited.p95, waited.worst, waited.decode_ms, piped.median, piped.p95, piped.worst, piped.decode_ms, static_cast<long long>(piped.pipelined));
  std::cout << text << std::endl;
  require(!waited.pipelined, "The test switch did not turn the pipeline off");
  // Held back until the GPU is done, not until the next packet: well inside one 8.3 ms interval
  // more than the old path took.
  require(piped.median <= waited.median + 2.0, "Pictures come out later with the pipeline than without it");
}
void pipeline(uint32_t width, uint32_t height) {
  const auto units = encode(width, height, 120);
  const Piped cpu = piped(units, width, height, false), gpu = piped(units, width, height, true);
  // The same decoded pictures through two converters: at most the rounding the engine's own
  // conversion self-test allows.
  const auto differ = [](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    uint64_t wrong = 0; if (a.size() != b.size()) return UINT64_MAX;
    for (size_t i = 0; i < a.size(); ++i) if (std::abs(int(a[i]) - int(b[i])) > 3) ++wrong;
    return wrong;
  };
  const uint64_t middle = differ(cpu.middle, gpu.middle), last = differ(cpu.last, gpu.last), apart = differ(cpu.middle, cpu.last);
  char text[768];
  std::snprintf(text, sizeof(text), "{\"size\":\"%ux%u\",\"case\":\"pipeline\",\"pictures\":%zu,\"hardwareDecode\":%s,\"texturePath\":%lld,\"pipelined\":%lld,\"wrongMiddle\":%llu,\"wrongLast\":%llu,\"middleAndLastDiffer\":%llu,\"gpuDecodeMs\":%.2f,\"gpuWaitMs\":%.2f,\"gpuWallMs\":%.0f,\"cpuDecodeMs\":%.2f,\"cpuWallMs\":%.0f,\"gpuPublishDelayMs\":%.2f,\"cpuPublishDelayMs\":%.2f}",
                width, height, units.size(), gpu.hw ? "true" : "false", static_cast<long long>(gpu.path), static_cast<long long>(gpu.pipelined),
                static_cast<unsigned long long>(middle), static_cast<unsigned long long>(last), static_cast<unsigned long long>(apart), gpu.decode_ms, gpu.wait_ms, gpu.wall_ms, cpu.decode_ms, cpu.wall_ms, gpu.delay_ms, cpu.delay_ms);
  std::cout << text << std::endl;
  require(apart > 0, "The two points of the stream show the same picture: the comparison proves nothing");
  require(!middle && !last, "A picture differs between the CPU path and the GPU path");
  require(!cpu.pipelined, "The CPU path held a picture back");
}

// stall-part-v1: a gap says where the decoding thread was. Nothing came: it waited. Flutter took long to
// be told of a picture: that, while the next packets stood in the queue.
void stallParts() {
  const auto units = encode(640, 360, 4);
  Registrar registrar; multitap::RemoteMediaSession owner(&registrar, {}, nullptr);
  int64_t lease = 1, texture = -1;
  check(owner.Start(lease, 640, 360, false, texture, {}, false), "Start");
  const auto send = [&](size_t i) { push(owner, lease, envelope(units[i].bytes.data(), units[i].bytes.size(), units[i].pts, i == 0)); };
  const auto shown = [&](int64_t count) { require(until([&] { return integer(stats(owner, lease), "decodedFrames") >= count; }), "Picture not decoded"); };
  const auto newest = [&] {
    const auto s = stats(owner, lease); const auto at = s.find(V("stalls")); require(at != s.end(), "No stall list");
    std::vector<int64_t> found;
    for (const auto& item : std::get<flutter::EncodableList>(at->second)) {
      std::vector<int64_t> values; for (const auto& value : std::get<flutter::EncodableList>(item)) values.push_back(value.LongValue());
      require(values.size() == 18, "A stall record of another length"); if (values[0] == 1) found = values;
    }
    return found;
  };
  send(0); shown(1); require(newest().empty(), "A stall before the second picture");
  std::this_thread::sleep_for(std::chrono::milliseconds(400)); send(1); shown(2);
  auto record = newest();
  require(record.size() == 18 && record[15] == multitap::PartClock::waiting && record[16] >= 300 && record[16] <= record[2] + 1 && record[17] < 200, "A gap without packets is not one of waiting");
  registrar.hold_ms = 400; send(2); std::this_thread::sleep_for(std::chrono::milliseconds(50)); send(3); shown(4);
  record = newest();
  require(record.size() == 18 && record[1] == 2 && record[15] == multitap::PartClock::handover && record[16] >= 300, "A gap spent telling Flutter of a picture is not named so");
  std::cout << "{\"case\":\"stallParts\",\"waitedMs\":" << record[16] << ",\"cpuMs\":" << record[17] << "}" << std::endl;
}
// The first graphics card of this PC, as the app gets it from Flutter.
ComPtr<IDXGIAdapter> card() {
  ComPtr<IDXGIFactory1> factory; check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "DXGI factory");
  ComPtr<IDXGIAdapter1> candidate;
  for (UINT i = 0; factory->EnumAdapters1(i, &candidate) != DXGI_ERROR_NOT_FOUND; ++i, candidate.Reset()) {
    DXGI_ADAPTER_DESC1 desc{}; candidate->GetDesc1(&desc);
    if (!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && desc.VendorId != 0x1414) return candidate;
  }
  needCard(false); return {};
}
// The three ways one monitor's pictures are made: the processor alone, the card (its decoder and its conversion),
// and the card's part on Windows' software renderer, which every machine has.
multitap::RemoteEngine::Options pathOptions(const std::string& path) {
  multitap::RemoteEngine::Options options;
  if (path == "card") { options.hardware_decode = options.gpu_present = true; options.render_adapter = card(); }
  if (path == "warp") options.gpu_present = options.allow_software_render = options.warp_render = true;
  return options;
}
// To the engine itself; a full queue is waited for, as by push.
void offer(multitap::RemoteEngine& engine, const std::vector<uint8_t>& packet) {
  const auto end = Clock::now() + std::chrono::seconds(30);
  for (;;) {
    const auto pushed = engine.Offer(packet);
    if (pushed == multitap::MediaPushResult::accepted) return;
    require(pushed == multitap::MediaPushResult::full && Clock::now() < end, "Packet rejected");
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}
// One packet with `count` tiles from `first` on, all of one grey.
std::vector<uint8_t> greyTiles(uint32_t width, uint32_t height, uint32_t sequence, uint64_t pts, uint32_t first, uint32_t count, uint8_t shade) {
  constexpr size_t side = multitap::lossless::tileSize;
  const std::vector<uint8_t> grey(side * side * 4, shade);
  multitap::lossless::PayloadBuilder builder(width, height, sequence, multitap::lossless::noDrop, {});
  for (uint32_t index = first; index < first + count; ++index) builder.add(uint16_t(index), grey.data(), side * 4);
  const auto payload = builder.finish();
  return envelope(payload.data(), payload.size(), pts, false);
}
// stream-size-v1: the busy share the Host hears is the decoding thread's. Here pictures come without a pause, each
// under a screen full of lossless tiles, so the thread has no time left, whether it decodes, draws the tiles over the
// picture or waits for the graphics card. The app takes decodeBusyMs where an engine reports it and decodeTotalMs
// where not (remote_session.dart); the latter leaves out what the tiles cost, and since 1.1.98 that is also the wait
// for the card: the Host heard of an idle decoder and kept a frame rate the PC could not follow.
// The share of one such run, of 1.
double busyRun(const std::string& path, uint32_t width, uint32_t height) {
  const auto options = pathOptions(path);
  const auto units = encode(width, height, 120);
  Registrar registrar; multitap::RemoteEngine engine(&registrar, options);
  require(engine.Start(width, height, false) >= 0, "Start");
  const auto video = [&](size_t i) { offer(engine, envelope(units[i].bytes.data(), units[i].bytes.size(), units[i].pts, i == 0)); };
  const uint32_t tiles = multitap::lossless::tileColumns(width) * multitap::lossless::tileRows(height);
  video(0); offer(engine, greyTiles(width, height, 1, units[1].pts - 1, 0, tiles, 200)); video(1);
  require(until([&] { return integer(engine.Stats(), "decodeCalls") >= 2; }), "First pictures");
  const auto before = engine.Stats(); const auto began = Clock::now();
  for (size_t i = 2; i < units.size(); ++i) video(i);
  require(until([&] { return integer(engine.Stats(), "decodeCalls") >= int64_t(units.size()); }), "Pictures did not all arrive");
  const double wall = std::chrono::duration<double, std::milli>(Clock::now() - began).count();
  const auto after = engine.Stats();
  const auto spent = [&](const char* key) { return number(after, key) - number(before, key); };
  const bool told = after.find(V("decodeBusyMs")) != after.end();
  const double busy = told ? spent("decodeBusyMs") : spent("decodeTotalMs"), decode = spent("decodeTotalMs"), pictures = double(units.size() - 2);
  char text[400];
  std::snprintf(text, sizeof(text), "{\"case\":\"busyShare\",\"path\":\"%s\",\"size\":\"%ux%u\",\"pictures\":%.0f,\"wallMs\":%.0f,\"decodeMs\":%.2f,\"composeMs\":%.2f,\"busyPct\":%.0f,\"decodeOnlyPct\":%.0f}",
                path.c_str(), width, height, pictures, wall, decode / pictures, spent("losslessComposeMs") / pictures, busy * 100 / wall, decode * 100 / wall);
  std::cout << text << std::endl;
  require(integer(after, "losslessPresentTiles") == int64_t(tiles), "The tiles are not over the pictures");
  require(integer(after, "texturePath") == (path == "cpu" ? 0 : 1), "The engine did not take the path of this case");
  require(busy <= wall * 1.02, "The decoding thread was busy for longer than the time that passed");
  return busy / wall;
}
void busyShare(const std::string& path, uint32_t width, uint32_t height) {
  // A PC that is busy with something else only lowers a share (the thread that brings the pictures comes late), so the
  // highest of three is the engine's own.
  double share = 0; for (int round = 0; round < 3 && share < 0.9; ++round) share = std::max(share, busyRun(path, width, height));
  // From 90 % on the Host lowers the rate (apps/windows_host/src/stream_size.hpp).
  require(share >= 0.9, "A decoding thread without a pause is not reported as busy");
}
// Every pixel of a tile of the newest picture has the packet's grey.
bool shows(const multitap::RemoteEngine& engine, uint32_t width, uint32_t height, uint32_t index, uint8_t shade) {
  const auto latest = engine.Latest();
  if (!latest || latest->width != width || latest->height != height || latest->rgba.size() != size_t(width) * height * 4) return false;
  const auto r = multitap::lossless::tileRect(index, width, height);
  for (uint32_t y = r.y; y < r.y + r.height; ++y) for (uint32_t x = r.x; x < r.x + r.width; ++x) {
    const uint8_t* p = &latest->rgba[(size_t(y) * width + x) * 4];
    if (p[0] != shade || p[1] != shade || p[2] != shade) return false;
  }
  return true;
}
// Processor time of this process so far, in ms. By its cycles: GetProcessTimes counts whole clock ticks (15.6 ms),
// and work that comes sixty times a second falls into or beside them by chance.
double processorMs() {
  static const double perMs = [] {
    const auto began = Clock::now(); const uint64_t from = __rdtsc();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    return double(__rdtsc() - from) / std::chrono::duration<double, std::milli>(Clock::now() - began).count();
  }();
  ULONG64 cycles = 0; require(QueryProcessCycleTime(GetCurrentProcess(), &cycles), "Process cycles");
  return double(cycles) / perMs;
}
double sinceMs(Clock::time_point then) { return std::chrono::duration<double, std::milli>(Clock::now() - then).count(); }
// New tiles and the picture they belong to. The Host sends a tick's tiles right before its video, so the video is not
// queued yet when they arrive: shown at once, they cost a publication of the whole picture which the tick's own replaced
// some milliseconds later. They wait for it now (Options::tile_hold_ms, one picture time) and appear alone without one.
void tileHold(const std::string& path) {
  const uint32_t width = 640, height = 360;
  const auto units = encode(width, height, 2);
  auto options = pathOptions(path);
  options.fps = 4; const double hold = 250;  // one picture time, far longer than this loop's own steps
  Registrar registrar; multitap::RemoteEngine engine(&registrar, options);
  require(engine.Start(width, height, false) >= 0, "Start");
  const auto count = [&](const char* key) { return integer(engine.Stats(), key); };
  const auto video = [&](size_t i) { offer(engine, envelope(units[i].bytes.data(), units[i].bytes.size(), units[i].pts, i == 0)); require(until([&] { return count("decodeCalls") > int64_t(i); }), "Picture not decoded"); };
  uint32_t sequence = 0;
  const auto tile = [&](uint32_t index) { offer(engine, greyTiles(width, height, ++sequence, units[1].pts - 1, index, 1, uint8_t(100 + index))); require(until([&] { return count("losslessPackets") >= int64_t(sequence); }), "Tile packet not taken"); };
  const auto exact = [&](uint32_t index) { return shows(engine, width, height, index, uint8_t(100 + index)); };
  // 1) Tiles, then their video: one publication shows both.
  video(0); auto sent = Clock::now(); tile(21);
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  const auto waiting = engine.Stats(); bool inTime = sinceMs(sent) < hold;
  require(!inTime || (integer(waiting, "decodedFrames") == 1 && integer(waiting, "losslessRepublishes") == 0), "New tiles were shown before the picture they belong to");
  video(1); inTime = inTime && sinceMs(sent) < hold;
  std::this_thread::sleep_for(std::chrono::milliseconds(int(hold * 1.6)));
  const auto together = engine.Stats();
  require(exact(21), "The picture does not show the tiles that waited for it");
  if (inTime) require(integer(together, "decodedFrames") == 2 && integer(together, "losslessRepublishes") == 0 && integer(together, "losslessDeferred") == 1, "Tiles and their picture took more than one publication");
  else ++notMeasured;
  // 2) No picture comes: alone, once the time is up and not before.
  int64_t alone = integer(together, "losslessRepublishes"); sent = Clock::now(); tile(22);
  require(until([&] { return count("losslessRepublishes") > alone; }), "Tiles without a picture never appeared");
  const double waited = sinceMs(sent);
  require(waited >= hold - 1, "Tiles without a picture did not wait for one");
  require(exact(21) && exact(22), "Tiles shown alone are not exact");
  // 3) More tiles all the time do not put off the first ones.
  alone = count("losslessRepublishes");
  for (uint32_t index = 23; index < 35; ++index) { tile(index); std::this_thread::sleep_for(std::chrono::milliseconds(50)); }
  require(count("losslessRepublishes") > alone, "Tiles that keep coming were never shown");
  require(until([&] { return exact(34); }), "The last of many tiles did not appear");
  // 4) A hidden window: nothing is drawn and nothing polled for; the tiles are there when it is shown.
  engine.SetHidden(true); alone = count("losslessRepublishes"); tile(40);
  const double used = processorMs(); std::this_thread::sleep_for(std::chrono::milliseconds(int(hold * 2)));
  require(count("losslessRepublishes") == alone && processorMs() - used < hold, "Tiles of a hidden window were drawn, or kept the decoding thread awake");
  engine.SetHidden(false);
  require(until([&] { return exact(40); }), "The tiles of a hidden window did not appear when it was shown");
  // 5) Without a hold (tests compare with it): at once, as before.
  options.tile_hold_ms = 0; multitap::RemoteEngine before(&registrar, options);
  require(before.Start(width, height, false) >= 0, "Start");
  offer(before, envelope(units[0].bytes.data(), units[0].bytes.size(), units[0].pts, true)); require(until([&] { return integer(before.Stats(), "decodedFrames") >= 1; }), "First picture");
  sent = Clock::now(); offer(before, greyTiles(width, height, 1, units[1].pts - 1, 21, 1, 121));
  require(until([&] { return integer(before.Stats(), "losslessRepublishes") == 1; }), "Tiles were not shown without a hold");
  const double atOnce = sinceMs(sent); if (atOnce < hold) require(integer(before.Stats(), "losslessDeferred") == 0, "Tiles without a hold were counted as waiting"); else ++notMeasured;
  std::cout << "{\"case\":\"tileHold\",\"path\":\"" << path << "\",\"holdMs\":" << hold << ",\"publicationsWithPicture\":" << integer(together, "decodedFrames") - 1 << ",\"aloneAfterMs\":" << waited << ",\"withoutHoldMs\":" << atOnce << "}" << std::endl;
}
// Waits for a point in time to a fraction of a millisecond, without using the processor.
struct Sleeper {
  HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  Sleeper() { require(timer != nullptr, "High-resolution timer"); }
  ~Sleeper() { CloseHandle(timer); }
  Sleeper(const Sleeper&) = delete; Sleeper& operator=(const Sleeper&) = delete;
  void until(Clock::time_point at) {
    LARGE_INTEGER due; due.QuadPart = -std::chrono::duration_cast<std::chrono::nanoseconds>(at - Clock::now()).count() / 100;
    if (due.QuadPart < 0 && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, INFINITE);
  }
};
// What a pane that changes sixty times a second costs this PC: every tick a packet of new tiles and, 4 ms later, the
// tick's video. `hold` is Options::tile_hold_ms (0: the tiles at once, as before).
struct Ticks { double publications = 0, republished = 0, worker_ms = 0, processor_ms = 0, delay_ms = 0; size_t late = 0; };
Ticks ticks(const std::string& path, const std::vector<Unit>& units, uint32_t width, uint32_t height, int hold) {
  auto options = pathOptions(path); options.tile_hold_ms = hold;
  Registrar registrar; multitap::RemoteEngine engine(&registrar, options); Sleeper sleeper;
  require(engine.Start(width, height, false) >= 0, "Start");
  const auto video = [&](size_t i) { offer(engine, envelope(units[i].bytes.data(), units[i].bytes.size(), units[i].pts, i == 0)); };
  const auto tiles = [&](size_t i) { offer(engine, greyTiles(width, height, uint32_t(i), units[i].pts - 1, 300, 12, uint8_t(60 + i))); };
  video(0); tiles(1); video(1); require(until([&] { return integer(engine.Stats(), "decodeCalls") >= 2; }), "First pictures");
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  const auto before = engine.Stats(); const double used = processorMs(); const auto began = Clock::now(); Ticks result;
  for (size_t i = 2; i < units.size(); ++i) {
    const auto at = began + std::chrono::microseconds(16667 * int64_t(i - 2));
    sleeper.until(at); const auto sent = Clock::now(); tiles(i);
    sleeper.until(sent + std::chrono::milliseconds(4)); video(i); if (sinceMs(sent) > 12) ++result.late;
  }
  require(until([&] { return integer(engine.Stats(), "decodeCalls") >= int64_t(units.size()); }), "Pictures did not all arrive");
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  result.processor_ms = processorMs() - used;
  const auto after = engine.Stats(); const double pictures = double(units.size() - 2);
  const auto spent = [&](const char* key) { return number(after, key) - number(before, key); };
  result.publications = spent("decodedFrames"); result.republished = spent("republishedFrames"); result.processor_ms /= pictures;
  result.worker_ms = (spent("decodeBusyMs") + spent("losslessPacketMs")) / pictures; result.delay_ms = spent("publishDelayTotalMs") / spent("publishDelayFrames");
  require(shows(engine, width, height, 305, uint8_t(60 + units.size() - 1)), "The last tick's tiles are not in the newest picture");
  return result;
}
void changingPane(const std::string& path) {
  const uint32_t width = 1920, height = 1080;
  const auto units = encode(width, height, 122);
  for (int round = 0; round < 2; ++round) {
    const Ticks old = ticks(path, units, width, height, 0), now = ticks(path, units, width, height, -1);
    char text[640];
    std::snprintf(text, sizeof(text), "{\"case\":\"changingPane\",\"path\":\"%s\",\"ticks\":%zu,\"atOnce\":{\"publications\":%.0f,\"republished\":%.0f,\"workerMs\":%.2f,\"processorMs\":%.2f,\"delayMs\":%.2f,\"late\":%zu},\"held\":{\"publications\":%.0f,\"republished\":%.0f,\"workerMs\":%.2f,\"processorMs\":%.2f,\"delayMs\":%.2f,\"late\":%zu}}",
                  path.c_str(), units.size() - 2, old.publications, old.republished, old.worker_ms, old.processor_ms, old.delay_ms, old.late, now.publications, now.republished, now.worker_ms, now.processor_ms, now.delay_ms, now.late);
    std::cout << text << std::endl;
    // A tick whose video this loop itself brought late may show its tiles alone.
    require(now.republished <= double(now.late), "A tick's tiles were shown before their picture");
  }
}
struct Result { std::string json; };
// `tiles`: tile indices sent as one packet (pts one before the next picture).
std::string run(uint32_t width, uint32_t height, bool hardware) {
  const auto units = encode(width, height, 3);
  const auto source = label(width, height);
  const uint32_t columns = multitap::lossless::tileColumns(width), rows = multitap::lossless::tileRows(height);
  std::vector<uint16_t> tiles;
  for (uint32_t row = 1; row < std::min<uint32_t>(rows, 4); ++row) for (uint32_t column = 1; column < std::min<uint32_t>(columns, 6); ++column) tiles.push_back(uint16_t(row * columns + column));
  multitap::lossless::PayloadBuilder builder(width, height, 1, multitap::lossless::noDrop, {});
  for (const auto index : tiles) { const auto r = multitap::lossless::tileRect(index, width, height); builder.add(index, &source[(size_t(r.y) * width + r.x) * 4], size_t(width) * 4); }
  const auto payload = builder.finish();
  // What the CPU compositor makes of the same packet: the exact tile pixels.
  multitap::lossless::Compositor reference; reference.Configure(width, height, true);
  require(reference.Accept(payload.data(), payload.size()) == multitap::lossless::Compositor::Outcome::accepted && reference.presentTiles() == tiles.size(), "Reference compositor");

  // As the app: Flutter's render adapter (here the first hardware adapter of
  // this PC) decides whether pictures become shared GPU textures.
  Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
  if (hardware) {
    ComPtr<IDXGIFactory1> factory; check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "DXGI factory");
    ComPtr<IDXGIAdapter1> candidate;
    for (UINT i = 0; factory->EnumAdapters1(i, &candidate) != DXGI_ERROR_NOT_FOUND; ++i, candidate.Reset()) {
      DXGI_ADAPTER_DESC1 desc{}; candidate->GetDesc1(&desc);
      if (!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && desc.VendorId != 0x1414) { adapter = candidate; break; }
    }
    needCard(bool(adapter));
  }
  Registrar registrar; multitap::RemoteMediaSession owner(&registrar, {}, adapter);
  int64_t lease = 1, texture = -1;
  check(owner.Start(lease, width, height, false, texture, {}, hardware), "Start");
  push(owner, lease, envelope(units[0].bytes.data(), units[0].bytes.size(), units[0].pts, true));
  require(until([&] { return integer(stats(owner, lease), "decodedFrames") >= 1; }), "First picture");
  const auto first = stats(owner, lease);
  const int64_t path = integer(first, "texturePath");
  const bool hw = flag(first, "hardwareDecode");
  // Differences of the published picture from the tile pixels, over the tiles.
  const auto mismatches = [&](uint64_t& bled) {
    int64_t at = 0; uint64_t serial = 0;
    const auto latest = owner.Latest(at, serial);
    require(latest && latest->width == width && latest->height == height && latest->rgba.size() == size_t(width) * height * 4, "Published picture readback");
    uint64_t wrong = 0; bled = 0;
    for (const auto index : tiles) {
      const auto r = multitap::lossless::tileRect(index, width, height);
      const uint8_t* want = reference.tilePixels(index);
      for (uint32_t y = 0; y < r.height; ++y) for (uint32_t x = 0; x < r.width; ++x) {
        const uint8_t* g = &latest->rgba[(size_t(r.y + y) * width + r.x + x) * 4];
        const uint8_t* w = want + size_t(y) * width * 4 + size_t(x) * 4;
        if (g[0] != w[0] || g[1] != w[1] || g[2] != w[2]) { ++wrong; if (std::abs(int(g[0]) - w[0]) + std::abs(int(g[1]) - w[1]) + std::abs(int(g[2]) - w[2]) > 60) ++bled; }
      }
    }
    return wrong;
  };
  // 1) The tile packet alone: republished over the newest picture.
  const auto republishes = integer(stats(owner, lease), "losslessRepublishes");
  push(owner, lease, envelope(payload.data(), payload.size(), units[1].pts - 1, false));
  require(until([&] { return integer(stats(owner, lease), "losslessRepublishes") > republishes; }), "The tile packet was not republished");
  uint64_t bledAlone = 0; const auto wrongAlone = mismatches(bledAlone);
  // 2) The next pictures: every present tile over each decoded picture.
  for (unsigned n = 1; n < units.size(); ++n) push(owner, lease, envelope(units[n].bytes.data(), units[n].bytes.size(), units[n].pts, false));
  require(until([&] { return integer(stats(owner, lease), "decodedFrames") >= int64_t(units.size()); }), "Later pictures");
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  uint64_t bledVideo = 0; const auto wrongVideo = mismatches(bledVideo);
  const auto last = stats(owner, lease);
  const auto present = integer(last, "losslessPresentTiles"); const bool poisoned = flag(last, "losslessPoisoned");
  // 3) tiles-resync-v1. A tile packet lost on the way (sequence 2 never comes):
  // packet 3 poisons, the next picture is plain video. The Host's new source
  // (packet 1 again, asked for by the client) restarts the compositor: exact again.
  const auto packet = [&](uint32_t sequence) {
    multitap::lossless::PayloadBuilder next(width, height, sequence, multitap::lossless::noDrop, {});
    for (const auto index : tiles) { const auto r = multitap::lossless::tileRect(index, width, height); next.add(index, &source[(size_t(r.y) * width + r.x) * 4], size_t(width) * 4); }
    return next.finish();
  };
  const auto more = encode(width, height, 6);
  uint64_t at = units.back().pts;
  const auto picture = [&](unsigned n) { at += 16667; return envelope(more[n].bytes.data(), more[n].bytes.size(), at, more[n].key); };
  push(owner, lease, picture(0));  // an IDR of the second encoding: the decoder goes on from it
  const auto gap = packet(3);
  push(owner, lease, envelope(gap.data(), gap.size(), at + 16666, false));
  push(owner, lease, picture(1));
  require(until([&] { return flag(stats(owner, lease), "losslessPoisoned"); }), "A sequence gap did not poison the tiles");
  require(until([&] { return integer(stats(owner, lease), "decodedFrames") >= int64_t(units.size() + 2); }), "Picture after the gap");
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  uint64_t bledPoisoned = 0; const auto wrongPoisoned = mismatches(bledPoisoned);
  require(wrongPoisoned > 0 && integer(stats(owner, lease), "losslessRestarts") == 0, "Poisoned tiles still showed");
  const auto restart = packet(1);
  push(owner, lease, envelope(restart.data(), restart.size(), at + 16666, false));
  push(owner, lease, picture(2));
  require(until([&] { const auto s = stats(owner, lease); return !flag(s, "losslessPoisoned") && integer(s, "losslessRestarts") == 1 && integer(s, "decodedFrames") >= int64_t(units.size() + 3); }), "The restarted source was not taken");
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  uint64_t bledRestarted = 0; const auto wrongRestarted = mismatches(bledRestarted);
  // The source goes on from its packet 1: packet 2 is no gap.
  const auto second = packet(2);
  push(owner, lease, envelope(second.data(), second.size(), at + 16666, false));
  push(owner, lease, picture(3));
  require(until([&] { return integer(stats(owner, lease), "decodedFrames") >= int64_t(units.size() + 4); }), "Picture after the restarted source's packet 2");
  const auto after = stats(owner, lease);
  owner.Close();
  std::cout << "{\"size\":\"" << width << "x" << height << "\",\"case\":\"resync\",\"wrongPoisoned\":" << wrongPoisoned << ",\"wrongRestarted\":" << wrongRestarted << ",\"poisonedAfterPacket2\":" << (flag(after, "losslessPoisoned") ? "true" : "false") << "}" << std::endl;
  require(!wrongRestarted, "The tiles of the restarted source are not exact");
  require(!flag(after, "losslessPoisoned") && integer(after, "losslessRestarts") == 1, "The restarted source's packet 2 poisoned or restarted again");
  const std::string json = "{\"size\":\"" + std::to_string(width) + "x" + std::to_string(height) + "\",\"hardwareRequested\":" + (hardware ? "true" : "false") +
      ",\"hardwareDecode\":" + (hw ? "true" : "false") + ",\"texturePath\":" + std::to_string(path) + ",\"tiles\":" + std::to_string(tiles.size()) +
      ",\"presentTiles\":" + std::to_string(present) + ",\"poisoned\":" + (poisoned ? "true" : "false") +
      ",\"wrongAfterTiles\":" + std::to_string(wrongAlone) + ",\"bledAfterTiles\":" + std::to_string(bledAlone) +
      ",\"wrongAfterVideo\":" + std::to_string(wrongVideo) + ",\"bledAfterVideo\":" + std::to_string(bledVideo) + "}";
  std::cout << json << std::endl;
  require(present == int64_t(tiles.size()) && !poisoned, "The engine does not hold the tiles");
  require(!wrongAlone, "The tiles alone are not exact in the published picture");
  require(!wrongVideo, "The tiles are not exact over a decoded picture");
  return json;
}
}  // namespace

// --without-card: a machine without a graphics card leaves those parts out and
// counts them; everywhere else a card that is not found is a failure.
int main(int argc, char** argv) {
  const bool withoutCard = argc > 1 && !std::strcmp(argv[1], "--without-card");
  try {
    check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "COM");
    check(MFStartup(MF_VERSION), "Media Foundation");
    unsigned failures = 0;
    for (const bool hardware : {false, true}) for (const auto size : {std::pair<uint32_t, uint32_t>{640, 360}, {1920, 1080}}) {
      try { run(size.first, size.second, hardware); }
      catch (const NoCard& error) { withoutCard ? ++notMeasured : ++failures; std::cout << "{\"size\":\"" << size.first << "x" << size.second << "\",\"hardwareRequested\":true,\"left out\":\"" << error.what() << "\"}" << std::endl; }
      catch (const std::exception& error) { ++failures; std::cout << "{\"size\":\"" << size.first << "x" << size.second << "\",\"hardwareRequested\":" << (hardware ? "true" : "false") << ",\"failed\":\"" << error.what() << "\"}" << std::endl; }
    }
    for (const auto size : {std::pair<uint32_t, uint32_t>{640, 360}, {1920, 1080}}) {
      try { pipeline(size.first, size.second); pacing(size.first, size.second); }
      catch (const NoCard& error) { withoutCard ? ++notMeasured : ++failures; std::cout << "{\"size\":\"" << size.first << "x" << size.second << "\",\"case\":\"pipeline\",\"left out\":\"" << error.what() << "\"}" << std::endl; }
      catch (const std::exception& error) { ++failures; std::cout << "{\"size\":\"" << size.first << "x" << size.second << "\",\"case\":\"pipeline\",\"failed\":\"" << error.what() << "\"}" << std::endl; }
    }
    for (const char* path : {"cpu", "warp", "card"}) {
      try { busyShare(path, 1920, 1080); }
      catch (const NoCard& error) { withoutCard ? ++notMeasured : ++failures; std::cout << "{\"case\":\"busyShare\",\"path\":\"" << path << "\",\"left out\":\"" << error.what() << "\"}" << std::endl; }
      catch (const std::exception& error) { ++failures; std::cout << "{\"case\":\"busyShare\",\"path\":\"" << path << "\",\"failed\":\"" << error.what() << "\"}" << std::endl; }
      try { tileHold(path); changingPane(path); }
      catch (const NoCard& error) { withoutCard ? ++notMeasured : ++failures; std::cout << "{\"case\":\"tileHold\",\"path\":\"" << path << "\",\"left out\":\"" << error.what() << "\"}" << std::endl; }
      catch (const std::exception& error) { ++failures; std::cout << "{\"case\":\"tileHold\",\"path\":\"" << path << "\",\"failed\":\"" << error.what() << "\"}" << std::endl; }
    }
    try { stallParts(); }
    catch (const std::exception& error) { ++failures; std::cout << "{\"case\":\"stallParts\",\"failed\":\"" << error.what() << "\"}" << std::endl; }
    try { presenting(); }
    catch (const std::exception& error) { ++failures; std::cout << "{\"case\":\"presenting\",\"failed\":\"" << error.what() << "\"}" << std::endl; }
    try { presentingPace(); }
    catch (const std::exception& error) { ++failures; std::cout << "{\"case\":\"presentingPace\",\"failed\":\"" << error.what() << "\"}" << std::endl; }
    std::cout << "{\"kind\":\"lossless-engine-smoke\",\"checks\":" << checks << ",\"failures\":" << failures << ",\"notMeasured\":" << notMeasured << "}" << std::endl;
    MFShutdown();
    return failures ? 1 : 0;
  } catch (const std::exception& error) { std::cerr << "lossless engine smoke failed: " << error.what() << std::endl; return 1; }
}
