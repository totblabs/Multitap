// The actual legacy client RemoteEngine (CPU decoder, Flutter pixel-buffer
// publication) when its decoding cannot get the memory for a picture: the
// decoder's check (video_memory.h) is capped below one RGBA picture, the way it
// refuses when the viewing PC is short of memory. The stream ends with
// E_OUTOFMEMORY in Stats, the engine takes no more packets and stops; the
// process lives on, and a new engine (each connection makes one) decodes the
// same packets. Until 2026-12-18 the refusal, a std::bad_alloc on the decoding
// thread, ended the whole app. Production x264 encoder; the Flutter registrar
// is a fixture; no capture, relay or network.
#include "media.hpp"
#include "remote_engine.h"
#include "video_memory.h"
#include <cstdlib>
#include <iostream>
#include <thread>

namespace {
using V = flutter::EncodableValue;
constexpr int width = 640, height = 360, fps = 60, bitrate = 4000000;
unsigned checks = 0;
void require(bool ok, const char* reason) { ++checks; if (!ok) throw std::runtime_error(reason); }
int64_t integer(const flutter::EncodableMap& stats, const char* field) { return std::get<int64_t>(stats.at(V(field))); }
struct Registrar final : flutter::TextureRegistrar {
  int64_t RegisterTexture(flutter::TextureVariant*) override { return 1; }
  bool MarkTextureFrameAvailable(int64_t) override { return true; }
  void UnregisterTexture(int64_t, std::function<void()> callback) override { if (callback) callback(); }
  bool UnregisterTexture(int64_t id) override { UnregisterTexture(id, {}); return true; }
};
// Flat pictures, a key frame first.
std::vector<std::vector<uint8_t>> stream(int frames) {
  host::Encoder encoder(width, height, fps, bitrate, host::EncoderTuning{}, host::EncoderBackend::x264);
  std::vector<std::vector<uint8_t>> packets;
  const auto output = [&](host::Frame frame) { packets.push_back(host::mediaPacket(1, frame.ptsUs, frame.bytes, frame.key)); };
  std::vector<uint8_t> nv12(size_t(width) * height * 3 / 2);
  for (int frame = 0; frame < frames; ++frame) {
    std::fill(nv12.begin(), nv12.begin() + size_t(width) * height, uint8_t(40 + frame * 30));
    std::fill(nv12.begin() + size_t(width) * height, nv12.end(), uint8_t(128));
    encoder.encode(nv12.data(), uint64_t(frame) * 1000000 / fps, output);
  }
  encoder.finish(output);
  require(int(packets.size()) == frames && packets.front()[1] == 1, "The encoder did not give one packet per picture from a key frame");
  return packets;
}
template <class Done> flutter::EncodableMap await(multitap::RemoteEngine& engine, Done done, const char* reason) {
  for (const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(60);;) {
    auto stats = engine.Stats();
    if (done(stats)) return stats;
    require(std::chrono::steady_clock::now() < until, reason);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}
}

int main() {
  // A process ended by std::terminate (the failure this test guards) exits
  // with code 3 instead of asking Windows Error Reporting to show a window.
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
  try {
    host::Runtime runtime;
    const auto packets = stream(3);
    Registrar registrar;
    {
      multitap::RemoteEngine engine(&registrar);
      require(engine.Start(width, height, false) > 0, "Engine start");
      // The NV12 picture (1.5 bytes a pixel) fits; the RGBA one (4) does not.
      multitap::test_video_allocation_cap = uint64_t(width) * height * 3;
      require(engine.Push(packets[0]), "The queue refused the key frame");
      const auto stats = await(engine, [](const flutter::EncodableMap& s) { return integer(s, "error") != 0; }, "The engine did not report the refused picture");
      multitap::test_video_allocation_cap = 0;
      require(integer(stats, "error") == E_OUTOFMEMORY, "The refused picture did not end the stream with E_OUTOFMEMORY");
      require(engine.Latest() == nullptr, "A picture was published without its memory");
      require(engine.Offer(packets[1]) == multitap::MediaPushResult::stopped, "The failed engine still took packets");
      engine.Stop();
    }
    multitap::RemoteEngine next(&registrar);
    require(next.Start(width, height, false) > 0, "Engine start after the failure");
    for (const auto& packet : packets) require(next.Push(packet), "The queue refused a packet");
    await(next, [](const flutter::EncodableMap& s) { require(integer(s, "error") == 0, "The next engine failed"); return integer(s, "decodedFrames") >= 3 && integer(s, "queuedPackets") == 0; },
      "The next engine did not decode the stream");
    require(next.Latest() != nullptr, "The next engine published no picture");
    next.Stop();
    std::cout << "{\"kind\":\"client-engine-failure\",\"checks\":" << checks << ",\"refusedPicture\":\"E_OUTOFMEMORY\",\"processLived\":true,\"nextEngineDecoded\":3,\"actualEncoder\":\"x264\",\"actualRemoteEngine\":true,\"flutterRegistrarFixture\":true,\"actualNetwork\":false}\n";
    return 0;
  } catch (const std::exception& error) { std::cerr << "client engine failure: " << error.what() << '\n'; return 1; }
}
