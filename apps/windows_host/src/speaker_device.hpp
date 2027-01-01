#pragma once
// The Host's own USB speaker (virtual-speaker-v1): what a streamed desktop without a sound output device plays into. Without a device
// Windows has no sound at all: a program finds no output, and there is nothing to capture. When it is plugged in is virtual_speaker.hpp's.
//
// It is plugged in through the pinned usbip-win2 controller and a loopback USB/IP server of its own, as the Host's mouse
// (pointer_device.hpp) and pads (gamepad_device.hpp) are. It describes itself as a plain speaker of USB Audio Class 1.0 (48 kHz,
// 16 bit, two channels, mute and volume), so Windows drives it with its own USB audio driver. No new driver.
//
// - Nothing is heard here: the sound that Windows sends is counted and dropped. The stream takes it where it takes any sound,
//   at Windows' own loopback (media.cpp).
// - Windows' sound runs on this device's clock: a transfer of so many milliseconds is answered when that many milliseconds are
//   over (SpeakerPace), by a thread that sleeps until the next one is due and that waits for nothing but the next transfer
//   while nothing plays. Neither it nor the server is there while the speaker is not plugged in.
// - Isochronous transfers exist for this device only. A redirected device never gets one (usb_core.hpp, usb_policy.hpp).
// - Diagnostics: hostAction 250 stages speakerAttached / speakerFailed / speakerGone, fixed codes only.
#include "usb_redirection.hpp"
#include <algorithm>
#include <array>
#include <deque>

namespace host::usb::uac {
inline constexpr uint16_t vendor = 0x1209, product = 0x0003;             // pid.codes test ids, beside the mice's 0001 and 0002
inline constexpr uint8_t endpoint = 0x01;                                // isochronous OUT
inline constexpr uint32_t rate = 48000, channels = 2, sampleBytes = 2, frameBytes = channels * sampleBytes;
inline constexpr uint16_t packetBytes = uint16_t(rate / 1000 * frameBytes);   // one millisecond, what one packet carries
inline constexpr uint8_t inputTerminal = 1, featureUnit = 2, outputTerminal = 3;
// The volume Windows may set, in 1/256 dB: -60 dB to 0 dB, a quarter of a decibel apart.
inline constexpr int16_t volumeMin = -60 * 256, volumeMax = 0, volumeStep = 64;

inline const Bytes& deviceDescriptor() {
  static const Bytes bytes{18, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 64, vendor & 0xFF, vendor >> 8, product & 0xFF, product >> 8, 0x00, 0x01, 1, 2, 3, 1};
  return bytes;
}
// Interface 0 is the control (terminals and the mute and volume between them), interface 1 the sound: alternate setting 0 takes no
// bandwidth and is chosen while nothing plays, alternate setting 1 has the endpoint.
inline const Bytes& configurationDescriptor() {
  static const Bytes bytes = [] {
    const Bytes units{
        12, 0x24, 0x02, inputTerminal, 0x01, 0x01, 0, channels, 0x03, 0x00, 0, 0,        // what the USB bus brings: left and right front
        10, 0x24, 0x06, featureUnit, inputTerminal, 1, 0x01, 0x02, 0x02, 0,              // mute for both, a volume for each
        9, 0x24, 0x03, outputTerminal, 0x01, 0x03, 0, featureUnit, 0};                   // a speaker
    const auto control = uint16_t(9 + units.size());
    Bytes out{
        9, 0x02, 0, 0, 2, 1, 0, 0x80, 50,
        9, 0x04, 0, 0, 0, 0x01, 0x01, 0x00, 0,
        9, 0x24, 0x01, 0x00, 0x01, uint8_t(control), uint8_t(control >> 8), 1, 1};
    out.insert(out.end(), units.begin(), units.end());
    const Bytes sound{
        9, 0x04, 1, 0, 0, 0x01, 0x02, 0x00, 0,
        9, 0x04, 1, 1, 1, 0x01, 0x02, 0x00, 0,
        7, 0x24, 0x01, inputTerminal, 1, 0x01, 0x00,                                     // PCM, one frame of delay
        11, 0x24, 0x02, 0x01, channels, sampleBytes, sampleBytes * 8, 1, rate & 0xFF, rate >> 8 & 0xFF, rate >> 16,
        // Adaptive: the speaker follows the sender. One packet a millisecond; the driver writes the interval anew for its
        // high-speed controller (usbip-win2 fix_full_speed_endpoint_interval), which it does for a full-speed device only.
        9, 0x05, endpoint, 0x09, packetBytes & 0xFF, packetBytes >> 8, 1, 0, 0,
        7, 0x25, 0x01, 0x00, 0, 0, 0};
    out.insert(out.end(), sound.begin(), sound.end());
    out[2] = uint8_t(out.size()); out[3] = uint8_t(out.size() >> 8);
    return out;
  }();
  return bytes;
}
// 0 languages (US English), 1 maker, 2 product (the name Windows shows), 3 serial (one, so Windows keeps one device instance).
inline std::optional<Bytes> stringDescriptor(unsigned index) {
  if (index == 0) return Bytes{4, 0x03, 0x09, 0x04};
  const char* text = index == 1 ? "ToTB" : index == 2 ? "Multitap Speaker" : index == 3 ? "MULTITAP-SPEAKER" : nullptr;
  if (!text) return std::nullopt;
  Bytes out{0, 0x03};
  for (const char* c = text; *c; ++c) { out.push_back(uint8_t(*c)); out.push_back(0); }
  out[0] = uint8_t(out.size());
  return out;
}

// What Windows has set: it writes its own slider into the speaker and reads it back.
struct Level { bool mute = false; std::array<int16_t, channels> volume{}; bool operator==(const Level&) const = default; };

struct ControlAnswer { int32_t status = -32; Bytes data; };
// One control request; [sent] is the data of an OUT request, [setting] the alternate setting of the sound interface. Status 0 or
// -EPIPE (stall), and at most wLength bytes of an IN request.
inline ControlAnswer control(const uint8_t* setup, const Bytes& sent, Level& level, uint8_t& setting) {
  const unsigned type = setup[0], request = setup[1], value = unsigned(setup[2] | setup[3] << 8), index = unsigned(setup[4] | setup[5] << 8), length = unsigned(setup[6] | setup[7] << 8);
  std::optional<Bytes> data;
  bool ok = true;
  const auto word = [](int16_t v) { return Bytes{uint8_t(v), uint8_t(uint16_t(v) >> 8)}; };
  if (type == 0x80 && request == 6) {
    const unsigned kind = value >> 8, which = value & 0xFF;
    if (kind == 1 && which == 0) data = deviceDescriptor();
    else if (kind == 2 && which == 0) data = configurationDescriptor();
    else if (kind == 3) data = stringDescriptor(which);
    ok = data.has_value();
  }
  else if ((type == 0x80 || type == 0x81 || type == 0x82) && request == 0) data = Bytes{0, 0};   // GET_STATUS
  else if (type == 0x80 && request == 8) data = Bytes{1};                                        // GET_CONFIGURATION
  else if (type == 0x81 && request == 0x0A) { ok = index <= 1; if (ok) data = Bytes{uint8_t(index == 1 ? setting : 0)}; }                // GET_INTERFACE
  else if (type == 0x01 && request == 0x0B) { ok = index <= 1 && value <= index; if (ok && index == 1) setting = uint8_t(value); }     // SET_INTERFACE
  // The unit with the mute and the volume (wIndex: unit, interface 0). wValue: the control, and its channel (0 both, 1 left, 2 right).
  else if ((type == 0xA1 || type == 0x21) && index == unsigned(featureUnit) << 8) {
    const unsigned what = value >> 8, channel = value & 0xFF;
    if (what == 1 && channel == 0) {
      if (type == 0xA1) { ok = request == 0x81; if (ok) data = Bytes{uint8_t(level.mute)}; }
      else { ok = request == 0x01 && sent.size() == 1; if (ok) level.mute = sent[0] != 0; }
    } else if (what == 2 && channel >= 1 && channel <= channels) {
      auto& volume = level.volume[channel - 1];
      if (type == 0xA1) {
        ok = request >= 0x81 && request <= 0x84;
        if (ok) data = word(request == 0x81 ? volume : request == 0x82 ? volumeMin : request == 0x83 ? volumeMax : volumeStep);
      } else { ok = request == 0x01 && sent.size() == 2; if (ok) volume = std::clamp(int16_t(uint16_t(sent[0] | sent[1] << 8)), volumeMin, volumeMax); }
    } else ok = false;
  }
  // SET_CONFIGURATION, CLEAR/SET_FEATURE (device, interface, endpoint).
  else ok = (type == 0x00 && (request == 9 || request == 1 || request == 3)) || (type == 0x01 && (request == 1 || request == 3)) || (type == 0x02 && (request == 1 || request == 3));
  if (!ok) return {};
  ControlAnswer answer; answer.status = 0;
  if (data) { answer.data = std::move(*data); if (answer.data.size() > length) answer.data.resize(length); }
  return answer;
}
}  // namespace host::usb::uac

namespace host::usb {
// When each transfer is over. One follows the other without a gap while Windows keeps sending; a transfer that comes up to `slack`
// too late is still played where it belongs, so that a busy moment does not slow the sound down for good. After a longer pause the
// sound begins anew, and what was missing until then is lost for good: how much, and how much of that was the Host's own doing.
class SpeakerPace {
 public:
  using Clock = std::chrono::steady_clock;
  // On a Windows 11 kept at 70 % (four times 60 s each) process loopback had 7 holes with 100 ms and 29 with 20 ms, 26 of them in one play
  // that took 65.9 s: what comes later than this is time that the sound's clock has lost.
  static constexpr std::chrono::milliseconds usual{100};
  explicit SpeakerPace(std::chrono::milliseconds slack = usual) : slack_(slack) {}
  // `answered`: when Windows had the answer of the transfer before (not set: it still waits for it). Until then Windows could not know that
  // it was over, so that part of a pause is the Host's; the rest is the way through Windows and back.
  Clock::time_point add(Clock::time_point now, uint32_t packets, std::optional<Clock::time_point> answered = std::nullopt) {
    if (!running_ || now > end_ + slack_) {
      if (running_) { ++gaps_; lost_ += now - end_; own_ += std::clamp<Clock::duration>(answered.value_or(now) - end_, Clock::duration{}, now - end_); }
      end_ = now; running_ = true;
    }
    end_ += std::chrono::milliseconds(packets);
    return end_;
  }
  void stop() { running_ = false; }
  uint32_t gaps() const { return gaps_; }
  Clock::duration lost() const { return lost_; }
  Clock::duration own() const { return own_; }
 private:
  std::chrono::milliseconds slack_; Clock::time_point end_{}; bool running_ = false; uint32_t gaps_ = 0; Clock::duration lost_{}, own_{};
};

// The kernel's side of the speaker (called from the loopback server's connection thread, and its own clock's thread).
class SpeakerDeviceCore {
 public:
  struct Imported { uint8_t id = 0; ExportedDevice exported; };
  static constexpr uint8_t deviceId = 1;
  static constexpr bool isochronous = true;    // the server gives it the packets of a transfer (usb_redirection.hpp)
  static constexpr size_t maxWaiting = 64;     // Windows keeps a few transfers of ten milliseconds on their way
  using Clock = SpeakerPace::Clock;
  // Tests drive the clock; then no thread of its own completes anything, complete() does.
  std::function<Clock::time_point()> clock;
  std::chrono::milliseconds slack = SpeakerPace::usual;                  // the probe compares others; before it is plugged in
  // What Windows plays and asks, as it comes (the probe and the tests listen; the service does not). Set before it is plugged in.
  std::function<void(const Bytes&)> heard;
  std::function<void(const uint8_t* setup, const Bytes& sent, bool stalled)> asked;

  SpeakerDeviceCore() = default;
  ~SpeakerDeviceCore() { endClock(); }
  SpeakerDeviceCore(const SpeakerDeviceCore&) = delete;
  SpeakerDeviceCore& operator=(const SpeakerDeviceCore&) = delete;
  static std::string busId() { return busIdFor(1); }
  static ExportedDevice exportedDevice() {
    ExportedDevice device;
    device.busId = busId(); device.path = "/Multitap/speaker"; device.busNumber = 1; device.deviceNumber = 1;
    device.speed = 2;                                                    // full speed: one packet a millisecond
    device.vendor = uac::vendor; device.product = uac::product; device.bcdDevice = 0x0100;
    device.cls = 0; device.subclass = 0; device.protocol = 0; device.configurationValue = 1; device.configurations = 1; device.interfaces = 2;
    return device;
  }

  std::optional<Imported> importDevice(const std::string& bus, std::function<bool(const Bytes&)> toKernel, std::function<void()> closeKernel = {}) {
    {
      std::lock_guard lock(mutex_);
      if (bus != busId() || imported_) return std::nullopt;
      imported_ = true; toKernel_ = std::move(toKernel); closeKernel_ = std::move(closeKernel); waiting_.clear(); answered_ = {};
      pace_ = SpeakerPace(slack); setting_ = 0; level_ = {}; counted_ = {}; began_ = now(); configured_ = known_ = false;
    }
    if (!beginClock()) {                                                 // without it no transfer would ever be answered
      std::lock_guard lock(mutex_);
      imported_ = false; toKernel_ = {}; closeKernel_ = {}; return std::nullopt;
    }
    return Imported{deviceId, exportedDevice()};
  }
  // CMD_SUBMIT. false: the connection must end (a malformed or impossible request).
  bool submit(uint8_t id, const Urb& urb, Bytes data, std::vector<IsoPacket> packets = {}) {
    std::function<bool(const Bytes&)> send; Bytes reply; bool first = false, stalled = false;
    {
      std::lock_guard lock(mutex_);
      if (id != deviceId || !imported_) return false;
      if (urb.length < 0 || data.size() != (urb.direction == 1 ? size_t(0) : size_t(urb.length))) return false;
      const unsigned endpoint = urb.endpoint & 15;
      if (endpoint == (uac::endpoint & 15) && urb.direction == 0) {
        if (urb.packets <= 0 || size_t(urb.packets) != packets.size() || !isoPacketsFill(packets, data.size(), uac::packetBytes) || waiting_.size() >= maxWaiting) return false;
        if (std::any_of(waiting_.begin(), waiting_.end(), [&](const Waiting& one) { return one.seq == urb.seq; })) return false;   // a repeated sequence number
        const auto at = now(), due = pace_.add(at, uint32_t(packets.size()), waiting_.empty() ? std::optional(answered_) : std::nullopt);
        ++counted_.transfers; counted_.packets += packets.size(); counted_.bytes += data.size(); counted_.longestAhead = std::max<Clock::duration>(counted_.longestAhead, due - at);
        first = waiting_.empty();
        waiting_.push_back({urb.seq, due, std::move(packets)});
      } else {
        if (urb.packets > 0 || !packets.empty() || urb.length > 4096) return false;                // isochronous is only the sound
        send = toKernel_;
        const uint32_t devid = usb::deviceId(exportedDevice());
        if (endpoint == 0) {
          const bool in = (urb.setup[0] & 0x80) != 0;
          if (size_t(urb.setup[6] | urb.setup[7] << 8) != size_t(urb.length) || (urb.length != 0 && in != (urb.direction == 1))) return false;
          const auto answer = uac::control(urb.setup, data, level_, setting_);
          ++counted_.controls;
          if (answer.status != 0) { stalled = true; ++counted_.stalled; counted_.lastStalled = uint32_t(urb.setup[0]) << 8 | urb.setup[1]; }
          else if (urb.setup[0] == 0x00 && urb.setup[1] == 9) configured_ = urb.setup[2] != 0;
          else if (urb.setup[0] == 0x01 && urb.setup[1] == 0x0B) { if (urb.setup[4] == 1) pace_.stop(); known_ = true; }   // what it plays next begins anew
          else if (urb.setup[0] == 0xA1 || urb.setup[0] == 0x21) known_ = true;
          reply = encodeRetSubmit(urb.seq, devid, urb.direction, urb.endpoint, answer.status, in ? answer.data.data() : nullptr,
                                  in ? answer.data.size() : answer.status == 0 ? size_t(urb.length) : 0);
        } else reply = encodeRetSubmit(urb.seq, devid, urb.direction, urb.endpoint, -32, nullptr, 0);
      }
    }
    if (reply.empty()) {
      if (first && wake_) SetEvent(wake_);                               // its clock slept: nothing was due
      if (heard) heard(data);
      return true;
    }
    if (asked && (urb.endpoint & 15) == 0) asked(urb.setup, data, stalled);
    return !send || send(reply);
  }
  // CMD_UNLINK: a transfer that still waits is cancelled (-ECONNRESET); anything else was already answered (0).
  bool unlink(uint8_t id, const Urb& urb) {
    std::function<bool(const Bytes&)> send; Bytes reply;
    {
      std::lock_guard lock(mutex_);
      if (id != deviceId || !imported_) return false;
      const auto held = std::find_if(waiting_.begin(), waiting_.end(), [&](const Waiting& one) { return one.seq == urb.target; });
      const bool waiting = held != waiting_.end();
      if (waiting) { waiting_.erase(held); ++counted_.cancelled; if (waiting_.empty()) pace_.stop(); }
      send = toKernel_;
      reply = encodeRetUnlink(urb.seq, usb::deviceId(exportedDevice()), waiting ? -104 : 0);
    }
    return !send || send(reply);
  }
  // Answers every transfer that is over at this moment, in order. When the next one is over, or nothing when none waits.
  std::optional<Clock::time_point> complete() {
    for (;;) {
      std::function<bool(const Bytes&)> send; Bytes reply;
      {
        std::lock_guard lock(mutex_);
        if (!imported_ || waiting_.empty()) return std::nullopt;
        const auto at = now(); auto& next = waiting_.front();
        if (next.due > at) return next.due;
        counted_.latest = std::max<Clock::duration>(counted_.latest, at - next.due);
        const auto frame = std::chrono::duration_cast<std::chrono::milliseconds>(next.due - began_).count() - int64_t(next.packets.size());
        reply = encodeRetIsoOut(next.seq, usb::deviceId(exportedDevice()), uac::endpoint & 15, uint32_t(std::max<int64_t>(0, frame)) & 0x7fffffffu, next.packets);
        waiting_.pop_front(); ++counted_.completed; answered_ = at;
        send = toKernel_;
      }
      if (send && !send(reply)) return std::nullopt;                     // the connection has ended; its own thread says so
    }
  }
  // The kernel's connection ended: the device is gone (unplugged, or the controller went away). On that connection's own thread.
  void kernelClosed(uint8_t id) {
    std::function<void()> gone;
    { std::lock_guard lock(mutex_); if (id != deviceId || !imported_) return; }
    endClock();                                                          // before another connection can import it and begin a clock
    {
      std::lock_guard lock(mutex_);
      imported_ = configured_ = known_ = false; toKernel_ = {}; closeKernel_ = {}; waiting_.clear(); setting_ = 0; pace_.stop();
      gone = gone_;
    }
    if (gone) gone();
  }
  // Ends the kernel's connection now (the port could not be unplugged).
  void close() {
    std::function<void()> close;
    { std::lock_guard lock(mutex_); close = closeKernel_; }
    if (close) close();
  }
  void onGone(std::function<void()> hook) { std::lock_guard lock(mutex_); gone_ = std::move(hook); }
  bool imported() const { std::lock_guard lock(mutex_); return imported_; }
  // Windows has configured it, and its sound driver has asked for the volume or chosen a setting of the sound interface.
  bool ready() const { std::lock_guard lock(mutex_); return imported_ && configured_ && known_; }
  // Windows has opened it for sound (the alternate setting with the endpoint).
  bool playing() const { std::lock_guard lock(mutex_); return imported_ && setting_ == 1; }
  uac::Level level() const { std::lock_guard lock(mutex_); return level_; }
  size_t waiting() const { std::lock_guard lock(mutex_); return waiting_.size(); }
  struct Counted {
    uint32_t controls = 0, stalled = 0, lastStalled = 0, transfers = 0, completed = 0, cancelled = 0, gaps = 0; uint64_t packets = 0, bytes = 0;
    Clock::duration latest{}, longestAhead{};    // the latest answer, and the most sound Windows had on its way
    Clock::duration lost{}, own{};               // the sound that never played (the gaps), and how much of it the Host's late answers took
  };
  Counted counted() const { std::lock_guard lock(mutex_); auto out = counted_; out.gaps = pace_.gaps(); out.lost = pace_.lost(); out.own = pace_.own(); return out; }

 private:
  struct Waiting { uint32_t seq = 0; Clock::time_point due; std::vector<IsoPacket> packets; };
  Clock::time_point now() const { return clock ? clock() : Clock::now(); }
  bool beginClock() {
    if (clock) return true;
    endClock();
    wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr); ending_ = false;
    if (!wake_) return false;
    try { clockThread_ = std::thread([this] { run(); }); } catch (...) { CloseHandle(wake_); wake_ = nullptr; return false; }
    return true;
  }
  void endClock() {
    ending_ = true;
    if (wake_) SetEvent(wake_);
    if (clockThread_.joinable()) clockThread_.join();
    if (wake_) { CloseHandle(wake_); wake_ = nullptr; }
  }
  void run() {
    // No memory, say: without its clock the speaker is of no use, and the service must not fall with it.
    try { answer(); } catch (...) { try { close(); } catch (...) { } }
  }
  void answer() {
    // Windows' sound engine waits for these answers: nothing of a busy desktop goes before them.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    const WinHandle held(CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS)); const HANDLE timer = held.value;
    while (!ending_) {
      const auto next = complete();
      if (ending_) break;
      if (!next) { WaitForSingleObject(wake_, INFINITE); continue; }
      const auto left = std::chrono::duration_cast<std::chrono::nanoseconds>(*next - now()).count() / 100;
      LARGE_INTEGER due{}; due.QuadPart = -std::max<int64_t>(1, left);
      if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) { const HANDLE both[2]{wake_, timer}; WaitForMultipleObjects(2, both, FALSE, INFINITE); }
      else WaitForSingleObject(wake_, DWORD(std::max<int64_t>(1, left / 10000)));
    }
  }
  mutable std::mutex mutex_;
  bool imported_ = false, configured_ = false, known_ = false; uint8_t setting_ = 0;
  std::function<bool(const Bytes&)> toKernel_; std::function<void()> closeKernel_, gone_;
  std::deque<Waiting> waiting_; SpeakerPace pace_; uac::Level level_; Counted counted_; Clock::time_point began_{}, answered_{};
  HANDLE wake_ = nullptr; std::atomic<bool> ending_{false}; std::thread clockThread_;
};

// Why the speaker could not be plugged in (hostAction 250 stage speakerFailed, error): 1..7 the controller's preparation (the Prepare
// value), 20 the loopback server did not start, 21 the controller did not plug it in, as for the pointer device.
inline constexpr uint32_t speakerServerFailed = 20, speakerAttachFailed = 21;

// The service's owner of the speaker. plug() returns at once (a thread does it); unplug() is done when it returns.
class SpeakerDevice {
 public:
  struct Options {
    DriverAccess driver = nativeDriverAccess();
    std::function<int(const std::string&, uint16_t, const std::string&)> attach = [](const std::string& host, uint16_t port, const std::string& bus) { return vhciAttach(host, port, bus); };
    std::function<bool(int)> detach = [](int port) { return vhciDetach(port); };
    std::function<void()> cancelAttach = [] { vhciCancelAttach(); };
    std::chrono::milliseconds refusedFor = std::chrono::minutes(10);     // how long a controller that refused is not asked again
    UsbIpAccess server;
  };
  explicit SpeakerDevice(Options options = {}) : options_(std::move(options)) {
    core_.onGone([this] {
      int port = 0;
      { std::lock_guard lock(mutex_); port = port_; port_ = 0; }
      if (port) { keptPorts().remove(port); recordUsbEvent(UsbStage::speakerGone, true, 1); }      // Windows let go of it, nobody here did
    });
  }
  ~SpeakerDevice() { unplug(); }
  SpeakerDevice(const SpeakerDevice&) = delete;
  SpeakerDevice& operator=(const SpeakerDevice&) = delete;

  // Whether the controller is there to plug into. Plugs nothing in; cheap enough to be asked every few seconds. Not for some minutes after
  // another product's controller or files that are not the pinned ones were found (one failed read answers so too), and not before the
  // next start of Windows, which starts the service anew, where the driver waits for that.
  bool possible() const {
    { std::lock_guard lock(mutex_); if (refusedUntil_ && SpeakerPace::Clock::now() < *refusedUntil_) return false; }
    try { return options_.driver.platformSupported && options_.driver.platformSupported() && options_.driver.packagePresent && options_.driver.packagePresent(); } catch (...) { return false; }
  }
  // Asks for the speaker. false: it cannot be had (possible()). Nothing more happens while it is there or on its way.
  bool plug() {
    if (!possible()) return false;
    std::lock_guard one(turn_);
    { std::lock_guard lock(mutex_); if (busy_ || (port_ > 0 && core_.imported())) return true; }
    settle();                                                            // an attempt that failed, or a speaker Windows let go of
    { std::lock_guard lock(mutex_); busy_ = true; leaving_ = false; failure_ = 0; }
    try { worker_ = std::thread([this] { attach(); }); }
    catch (...) { std::lock_guard lock(mutex_); busy_ = false; failure_ = speakerAttachFailed; }
    return true;
  }
  // Something was changed in Host settings, perhaps the controller (the service is not told what): what was refused for some minutes is
  // asked again. A driver that waits for the next start of Windows goes on waiting for it.
  void reconsider() { std::lock_guard lock(mutex_); if (refusedUntil_ != SpeakerPace::Clock::time_point::max()) refusedUntil_.reset(); }
  // Unplugs it, or stops it on its way, and ends its server.
  void unplug() { std::lock_guard one(turn_); settle(); }
  bool plugged() const { std::lock_guard lock(mutex_); return port_ > 0 && core_.imported(); }
  // Plugged in, and Windows' sound driver has taken it.
  bool ready() const { return plugged() && core_.ready(); }
  // Why the last plug() failed (speakerFailed's error); 0 while it did not, and while a new one is on its way.
  uint32_t failure() const { std::lock_guard lock(mutex_); return failure_; }
  bool idle() const { std::lock_guard lock(mutex_); return !busy_; }
  const SpeakerDeviceCore& core() const { return core_; }
  SpeakerDeviceCore& listened() { return core_; }                        // the probe and the tests: to set its hooks, before plug()

 private:
  Options options_;
  SpeakerDeviceCore core_;
  BasicUsbIpServer<SpeakerDeviceCore> server_;
  std::mutex turn_;                                                      // one plug() or unplug() at a time; before mutex_
  mutable std::mutex mutex_; std::thread worker_; std::atomic<bool> leaving_{false}, attaching_{false};
  bool busy_ = false; std::optional<SpeakerPace::Clock::time_point> refusedUntil_; int port_ = 0; uint32_t failure_ = 0;

  // Under turn_. Nothing of it is left: no attempt, no port, no connection, no server.
  void settle() {
    leaving_ = true;
    // The controller may take a plug-in's time. It is told to stop, and again while it goes on: one that only just begins does not hear the first.
    if (worker_.joinable()) {
      for (int n = 0; !idle(); ++n) { if (attaching_ && n % 10 == 0 && options_.cancelAttach) try { options_.cancelAttach(); } catch (...) { } Sleep(10); }
      worker_.join();
    }
    int port = 0;
    { std::lock_guard lock(mutex_); port = port_; port_ = 0; }
    if (port > 0) {
      keptPorts().remove(port);
      bool unplugged = false;
      try { unplugged = options_.detach && options_.detach(port); } catch (...) { }
      if (!unplugged) core_.close();
      recordUsbEvent(UsbStage::speakerGone, true, unplugged ? 0 : 2);
    }
    server_.stop();
  }
  void attach() {
    uint32_t failed = 0, cause = 0;
    try { plugIn(failed, cause); } catch (...) { failed = speakerAttachFailed; cause = 1; }
    if (leaving_) failed = 0;                                            // told to stop, which is no failure
    if (failed) recordUsbEvent(UsbStage::speakerFailed, false, failed, cause);
    std::lock_guard lock(mutex_);
    busy_ = false; failure_ = failed;
  }
  void plugIn(uint32_t& failed, uint32_t& cause) {
    // From the preparation until the port is kept: no sweep of a USB session runs in between. Another device on its way may hold this for
    // long, and unplug() does not wait for that one.
    std::unique_lock serial(controllerLock(), std::defer_lock);
    while (!serial.try_lock()) { if (leaving_) return; Sleep(20); }
    // Its own preparation never sweeps: a USB session's devices may be attached now.
    const auto prepared = prepareController(options_.driver, leaving_, false);
    if (prepared != Prepare::ready) {
      failed = uint32_t(prepared);
      const bool restart = prepared == Prepare::restartRequired, refused = prepared == Prepare::signatureInvalid || prepared == Prepare::otherInstallation;
      if (restart || refused) { std::lock_guard lock(mutex_); refusedUntil_ = restart ? SpeakerPace::Clock::time_point::max() : SpeakerPace::Clock::now() + options_.refusedFor; }
      return;
    }
    const uint16_t server = server_.start(core_, options_.server);
    if (!server) { failed = speakerServerFailed; cause = uint32_t(WSAGetLastError()); return; }
    // A USB session that ends stops every plug-in of the machine, this one too: then once more.
    for (int tries = 0; tries < 2 && !leaving_; ++tries) {
      for (int n = 0; n < 100 && core_.imported() && !leaving_; ++n) Sleep(10);      // the connection of the first try
      int port = 0;
      { struct Way { std::atomic<bool>& on; ~Way() { on = false; } } way{attaching_}; attaching_ = true;
        if (!leaving_ && options_.attach) port = options_.attach("127.0.0.1", server, SpeakerDeviceCore::busId()); }
      failed = port > 0 ? 0 : speakerAttachFailed; cause = 0;
      if (port <= 0) continue;
      keptPorts().add(port);
      bool lost = false;
      { std::lock_guard lock(mutex_); lost = !core_.imported(); port_ = lost ? 0 : port; }      // settle() waits for this thread, then takes it away again
      if (!lost) { recordUsbEvent(UsbStage::speakerAttached, true, 0, uint32_t(port)); return; }
      // Its connection has ended already, and the port with it: the number may be another device's by now.
      keptPorts().remove(port); failed = speakerAttachFailed; cause = 2;
    }
  }
};

// The service's one speaker (set while the service runs; null otherwise).
inline std::atomic<SpeakerDevice*>& serviceSpeakerDevice() { static std::atomic<SpeakerDevice*> device{nullptr}; return device; }
}  // namespace host::usb
