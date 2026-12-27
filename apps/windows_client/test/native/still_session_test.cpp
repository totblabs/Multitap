// What an open desktop costs this PC while nothing happens on it: the threads that look whether there is something to do
// let the processor rest until there is, and are at it at once then. Counted are Windows' own numbers (thread_wakes.h).
// The sound thread is the real one on this PC's default device and plays digital silence (left out where there is no
// device). The pad thread is the real one behind its channel, with pads that the test puts in. Nothing is shown.
#include "gamepad_input.h"
#include "remote_audio.h"
#include "thread_wakes.h"
#include <mmsystem.h>
#include <opus.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// Flutter's side of the pads' channel. The codec is its own (made by the build of the app, so CMake cannot name the file);
// what answers a call stands in for one that needs its whole DLL.
#include "standard_codec.cc"
namespace flutter::internal {
ReplyManager::ReplyManager(BinaryReply reply_handler) : reply_handler_(std::move(reply_handler)) {}
ReplyManager::~ReplyManager() = default;
void ReplyManager::SendResponseData(const std::vector<uint8_t>* data) { if (const auto reply = std::exchange(reply_handler_, nullptr)) reply(data ? data->data() : nullptr, data ? data->size() : 0); }
}  // namespace flutter::internal

namespace {
using V = flutter::EncodableValue;
using Clock = std::chrono::steady_clock;
int checks = 0;
void require(bool ok, const std::string& what) { ++checks; if (!ok) throw std::runtime_error(what); }
double since(Clock::time_point from) { return std::chrono::duration<double, std::milli>(Clock::now() - from).count(); }
std::string told(const ThreadWakes::Rate& rate) { return "{\"wakesPerSecond\":" + std::to_string(rate.wakes) + ",\"processorMsPerSecond\":" + std::to_string(rate.processorMs) + "}"; }

// ---- Sound ------------------------------------------------------------------------
struct Packet { uint64_t pts; std::vector<uint8_t> payload; };
// Digital silence as the Host would send it: a sequence number before each 10 ms Opus packet.
std::vector<Packet> silence(size_t count, uint16_t first) {
  int error = 0; OpusEncoder* encoder = opus_encoder_create(48000, 2, OPUS_APPLICATION_RESTRICTED_LOWDELAY, &error); require(error == OPUS_OK, "Encoder");
  opus_encoder_ctl(encoder, OPUS_SET_BITRATE(128000));
  const std::vector<int16_t> pcm(480 * 2); std::vector<Packet> out;
  for (size_t n = 0; n < count; ++n) {
    const uint16_t sequence = uint16_t(first + n); std::vector<uint8_t> payload(2 + 1143);
    const int length = opus_encode(encoder, pcm.data(), 480, payload.data() + 2, 1143); require(length > 0, "Encode");
    payload[0] = uint8_t(sequence); payload[1] = uint8_t(sequence >> 8); payload.resize(2 + size_t(length)); out.push_back({uint64_t(sequence) * 10000, std::move(payload)});
  }
  opus_encoder_destroy(encoder); return out;
}
std::string sound() {
  const auto others = ThreadWakes::Threads();
  multitap::RemoteAudio audio; audio.Start(true); Sleep(800);
  if (FAILED(audio.error())) return "{\"case\":\"sound\",\"skipped\":\"no sound device\"}";
  const auto quiet = [&](const std::string& when) { const auto rate = ThreadWakes::Of(others, 2000); require(rate.wakes >= 0 && rate.wakes < 60, "The sound thread does not rest " + when + ": " + told(rate)); return told(rate); };
  std::string out = "{\"case\":\"sound\",\"resting\":[" + quiet("before the first sound");
  std::string begins;
  uint16_t sequence = 0;
  for (int time = 0; time < 2; ++time) {
    const auto packets = silence(60, sequence); const uint64_t played = audio.played_frames(); double heard = -1;
    // A pause of the desktop's sound shows in the capture's clock and not in the numbers.
    const uint64_t pause = uint64_t(time) * 5000000; const auto began = Clock::now();
    for (size_t n = 0; n < packets.size(); ++n) {
      while (since(began) < double(n) * 10) { if (heard < 0 && audio.played_frames() > played) heard = since(began); Sleep(1); }
      require(audio.Push(packets[n].pts + pause, packets[n].payload.data(), packets[n].payload.size()), "A packet was refused");
    }
    sequence = uint16_t(sequence + packets.size());
    require(heard >= 0 && heard < 150, "The sound did not begin with its packets: " + std::to_string(heard) + " ms"); begins += (time ? "," : "") + std::to_string(heard);
    Sleep(400); require(audio.played_frames() - played >= 58 * 480, "Not all of it was played: " + std::to_string(audio.played_frames() - played) + " frames");
    out += "," + quiet("after a sound");
  }
  const auto began = Clock::now(); audio.Stop(); const double stopped = since(began); require(stopped < 500, "The end waited for a thread at rest");
  return out + "],\"beginsAfterMs\":[" + begins + "],\"stopMs\":" + std::to_string(stopped) + "}";
}

// ---- Pads -------------------------------------------------------------------------
// The pads the test puts in, and how often each place was asked.
std::atomic<bool> there[XUSER_MAX_COUNT]; std::atomic<int> asked[XUSER_MAX_COUNT]; std::atomic<uint32_t> pressed[XUSER_MAX_COUNT];
DWORD WINAPI pads(DWORD slot, XINPUT_STATE* state) {
  ++asked[slot]; if (!there[slot]) return ERROR_DEVICE_NOT_CONNECTED;
  const uint32_t n = pressed[slot]; *state = {}; state->dwPacketNumber = n; state->Gamepad.wButtons = WORD(n & 0xffff); return ERROR_SUCCESS;
}
// Dart's end of the channel.
class Messenger final : public flutter::BinaryMessenger {
 public:
  struct Call { std::string method; int slot, buttons; };
  void Send(const std::string&, const uint8_t* message, size_t size, flutter::BinaryReply) const override {
    const auto call = flutter::StandardMethodCodec::GetInstance().DecodeMethodCall(message, size); require(call != nullptr, "A call that Dart could not read");
    if (const auto* slot = std::get_if<int32_t>(call->arguments())) { calls.push_back({call->method_name(), *slot, 0}); return; }
    const auto& map = std::get<flutter::EncodableMap>(*call->arguments()); calls.push_back({call->method_name(), std::get<int32_t>(map.at(V("slot"))), std::get<int32_t>(map.at(V("buttons")))});
  }
  void SetMessageHandler(const std::string&, flutter::BinaryMessageHandler handler) override { handler_ = std::move(handler); }
  void Ask(const char* method) {
    const auto message = flutter::StandardMethodCodec::GetInstance().EncodeMethodCall(flutter::MethodCall<V>(method, nullptr)); bool answered = false;
    handler_(message->data(), message->size(), [&](const uint8_t*, size_t size) { answered = size > 0; }); require(answered, std::string(method) + " was not answered");
  }
  mutable std::vector<Call> calls;

 private:
  flutter::BinaryMessageHandler handler_;
};
std::string gamepads() {
  const HWND window = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr); require(window != nullptr, "Message window");
  Messenger dart; const auto others = ThreadWakes::Threads(); multitap::GamepadInput input(&dart, window); input.PadsForTests(pads);
  const auto within = [&](double ms, const std::function<bool()>& done) {
    for (const auto began = Clock::now();;) {
      MSG message; while (PeekMessageW(&message, window, 0, 0, PM_REMOVE)) if (!input.HandleMessage(message.message)) DispatchMessageW(&message);
      if (done()) return since(began); if (since(began) > ms) return -1.0; Sleep(1);
    }
  };
  const auto heard = [&](const char* method, int slot, int buttons) { return [&dart, method, slot, buttons] { for (const auto& call : dart.calls) if (call.method == method && call.slot == slot && call.buttons == buttons) return true; return false; }; };
  const auto askedOver = [&](int slot, DWORD ms) { const int before = asked[slot]; within(ms, [] { return false; }); return asked[slot] - before; };
  const auto resting = [&](const std::string& when) {
    const int before = asked[0]; const auto rate = ThreadWakes::Of(others, 3000); const int looks = asked[0] - before;
    require(looks >= 2 && looks <= 4, "An empty place is looked at once a second, " + when + ": " + std::to_string(looks) + " in three"); require(rate.wakes >= 0 && rate.wakes < 60, "The pad thread does not rest " + when + ": " + told(rate)); return told(rate);
  };
  dart.Ask("start"); std::string out = "{\"case\":\"pads\",\"resting\":[" + resting("without a pad");
  // One comes: seen within a second, as before, and read 250 times a second from then on.
  pressed[1] = 1; there[1] = true; const double came = within(1300, heard("state", 1, 1)); require(came >= 0, "A pad that came was not seen");
  { const int before = asked[0]; const int reads = askedOver(1, 2000); require(reads >= 240, "A pad is not read often enough: " + std::to_string(reads) + " times in two seconds"); const int looks = asked[0] - before; require(looks >= 1 && looks <= 3, "The empty places are asked too often or too rarely beside a pad: " + std::to_string(looks)); }
  double press = 0; for (int n = 2; n < 12; ++n) { pressed[1] = uint32_t(n); const double took = within(300, heard("state", 1, n)); require(took >= 0, "A press came late"); press = std::max(press, took); }
  // A second one beside it; the first goes, the other stays.
  pressed[3] = 7; there[3] = true; require(within(1300, heard("state", 3, 7)) >= 0, "A second pad was not seen");
  there[1] = false; require(within(300, heard("removed", 1, 0)) >= 0, "A pad that went was not told"); pressed[3] = 8; require(within(300, heard("state", 3, 8)) >= 0 && askedOver(3, 1000) >= 120, "The pad that stayed is read more slowly");
  there[3] = false; require(within(300, heard("removed", 3, 0)) >= 0, "The last pad that went was not told");
  out += "," + resting("after the last pad");
  dart.calls.clear(); there[2] = true; pressed[2] = 3; require(within(1300, heard("state", 2, 3)) >= 0, "A pad that came later was not seen");
  there[2] = false; require(within(300, heard("removed", 2, 0)) >= 0, "Gone again");
  const auto began = Clock::now(); dart.Ask("stop"); const double stopped = since(began); require(stopped < 300, "The end waited for a thread at rest");
  // Started again: a pad that is there already is seen at once.
  dart.calls.clear(); there[0] = true; pressed[0] = 5; dart.Ask("start"); require(within(300, heard("state", 0, 5)) >= 0, "A pad that is there at the start was not seen at once"); there[0] = false; dart.Ask("stop");
  DestroyWindow(window);
  return out + "],\"cameAfterMs\":" + std::to_string(came) + ",\"pressMs\":" + std::to_string(press) + ",\"stopMs\":" + std::to_string(stopped) + "}";
}
}  // namespace

int main() {
  timeBeginPeriod(1);  // as the app has it (Flutter asks for it): without it Windows stretches the short waits
  int failed = 0;
  for (const auto& part : {sound, gamepads}) try { std::cout << part() << std::endl; } catch (const std::exception& error) { ++failed; std::cerr << "FAILED: " << error.what() << std::endl; }
  std::cout << "{\"kind\":\"still-session-test\",\"checks\":" << checks << ",\"failed\":" << failed << "}" << std::endl;
  timeEndPeriod(1);
  return failed;
}
