#pragma once
// virtual-speaker-v1: a streamed desktop on which Windows has no sound output device gets one from its Host, so that it is heard.
// The rules, without Windows objects (virtual_speaker_test.cpp checks them). The speaker itself is speaker_device.hpp: a USB
// speaker on the Host's own USB/IP server, which Windows drives with its own USB audio driver. What Windows says of its outputs
// is virtual_speaker_native.hpp, the file below virtual_speaker_store.hpp.
//  - Need: the stream's sound thread (media.cpp Loopback::run) asks Windows for its default output only when its capture does not
//    itself show that there is one. An answer "there is none" that stands for a moment (OutputWatch) is a need, and the worker
//    tells the service (worker.speaker.output). No answer is no need, and neither is that one while Windows' sound service does
//    not run: nothing is plugged in on a guess. A desktop whose device stays hears of none of this: no message, no speaker.
//  - Plug: the service has the speaker plugged in once for a stream (VirtualSpeaker). A stream that restarts inside its session (a
//    resize, a lock) is the same stream, and so is one that goes on after its network was away. A speaker that cannot be had, does
//    not come, brings no output or goes away is one record and the silence of before; the next stream tries again.
//  - Memory: a desktop that needed it has it from the next stream's first moment on, before the display changes that take the real
//    device along (the sound of a monitor or a television goes with its picture). Kept in a file of the service. It goes when a
//    stream with sound of at least SpeakerPlan::proven passed in which another device was there all the time; a shorter one says
//    nothing, as a device may go a few seconds into a stream.
//  - End: it goes with the stream, however that ended (the service's own thread of the stream says so, also after a worker that
//    crashed), and with the service. It stays for SpeakerPlan::handOver first, so a stream that follows at once takes it over and
//    Windows does not lose and find a sound device in between.
//  - Muting a physical PC's speakers (speaker_mute.hpp) leaves it alone.
//  - Journal: hostAction 313, numbers only.
#include "support.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace host {
inline constexpr const char* virtualSpeakerProtocol = "virtual-speaker-v1";
inline constexpr uint32_t virtualSpeakerAction = 313;
// The Host's report while the speaker can be plugged in at all.
inline std::string virtualSpeakerCapabilityField(bool possible) { return possible ? std::string(",\"virtualSpeakerProtocol\":\"") + virtualSpeakerProtocol + '"' : std::string(); }

// The speaker's USB identity (speaker_device.hpp; service.hpp checks that the two are the same), by which the worker tells it from
// a real device.
inline constexpr uint16_t virtualSpeakerVendor = 0x1209, virtualSpeakerProduct = 0x0003;
// `path`: the device interface that a sound endpoint is connected to ("{2}.\\?\usb#vid_1209&pid_0003&mi_00#...").
inline bool virtualSpeakerPath(const std::wstring& path) {
  static constexpr wchar_t digits[] = L"0123456789abcdef";
  const auto hex = [](uint16_t value) { std::wstring out; for (int shift = 12; shift >= 0; shift -= 4) out += digits[(value >> shift) & 15]; return out; };
  static const std::wstring own = L"\\usb#vid_" + hex(virtualSpeakerVendor) + L"&pid_" + hex(virtualSpeakerProduct);
  std::wstring text = path;
  for (auto& c : text) if (c >= L'A' && c <= L'Z') c = wchar_t(c - L'A' + L'a');
  const auto at = text.find(own);
  if (at == std::wstring::npos) return false;
  const size_t next = at + own.size();
  return next == text.size() || text[next] == L'&' || text[next] == L'#';
}

// --- What Windows plays into -------------------------------------------------------
enum class Output : uint8_t {
  unknown,   // Windows did not answer
  none,      // it has no output device
  stopped,   // its sound service does not run, so nothing can be said of a device and a speaker would not help
  there,     // it has a default one; whose it is was not asked, or could not be read
  own,       // the default one is the Host's speaker
  other,     // the default one is another device
};
// `others`: an active output that is certainly not the Host's speaker is there, the default one or not.
struct OutputLook { Output now = Output::unknown; bool others = false; bool operator==(const OutputLook&) const = default; };

// The worker's word to the service: {"type":"worker.speaker.output","sessionId","output","others"}. It never leaves the Host.
inline constexpr const char* speakerOutputType = "worker.speaker.output";
inline const char* outputName(Output output) {
  switch (output) { case Output::none: return "none"; case Output::stopped: return "stopped"; case Output::there: return "there"; case Output::own: return "own"; case Output::other: return "other"; default: return ""; }
}
inline std::string speakerOutputMessage(const std::string& sessionId, const OutputLook& look) {
  return std::string("{\"type\":\"") + speakerOutputType + "\",\"sessionId\":" + jsonQuote(sessionId) + ",\"output\":\"" + outputName(look.now) + "\",\"others\":" + (look.others ? "true" : "false") + '}';
}
inline std::optional<OutputLook> speakerOutput(const Json& message) {
  if (message.get("type").string() != speakerOutputType) return std::nullopt;
  const auto* others = std::get_if<bool>(&message.get("others").value);
  const auto name = message.get("output").string();
  if (!others) return std::nullopt;
  for (const auto output : {Output::none, Output::stopped, Output::there, Output::own, Output::other}) if (name == outputName(output)) return OutputLook{output, *others};
  return std::nullopt;
}
// The service's word to the worker of a stream that has the speaker from its start: say whose the output is. It goes right before the
// stream's start on the worker's pipe, so the first look at an output knows it (speaker_mute.hpp's too); a worker that told of a
// missing device says so by itself from then on.
inline constexpr const char* speakerWhoseType = "worker.speaker.whose";
inline std::string speakerWhoseMessage(const std::string& sessionId) { return std::string("{\"type\":\"") + speakerWhoseType + "\",\"sessionId\":" + jsonQuote(sessionId) + '}'; }

// What one worker knows of its session's sound output, over every run of its sound capture. Thread-safe.
class SoundOutputs {
 public:
  void whose() { whose_ = true; }
  bool whoseAsked() const { return whose_; }
  // true: there is one that the capture reads; false: there is none; nothing: not known now.
  void device(std::optional<bool> there) { device_ = !there ? -1 : *there ? 1 : 0; }
  // Whether this stream had a device before, or no answer of Windows: then one that is missing is given longer (OutputWatch).
  std::atomic<bool>& seen() { return seen_; }
  // stream.stats of one picture: `,"soundDevice":true|false`, or nothing while it is not known.
  std::string statsField() const { const int now = device_; return now < 0 ? std::string() : std::string(",\"soundDevice\":") + (now ? "true" : "false"); }
 private:
  std::atomic<bool> whose_{false}, seen_{false};
  std::atomic<int> device_{-1};
};

// One run of the sound capture: when Windows is asked for its output, and what is told. The audio thread only.
class OutputWatch {
 public:
  using Clock = std::chrono::steady_clock;
  using Time = Clock::time_point;
  // So long there has to be no device before it counts as missing: Windows changes its default device in two steps. Longer where this
  // stream had one, or Windows' sound service was only starting: what goes there comes back more often than not (another monitor, a dock).
  static constexpr std::chrono::milliseconds missingFor{300}, missingAgainFor{1500};
  static constexpr std::chrono::milliseconds again{100};      // while that is being found out
  static constexpr std::chrono::milliseconds slow{2000};      // while there is none, no answer, or the endpoint is not captured (a change is heard of at once)
  static constexpr std::chrono::milliseconds whoseAgain{10000};  // a device that is not the default one comes and goes without a word
  // Windows does not say whose the default device is: asked again so often, and then it is a device like any other (as speaker_mute_native.cpp).
  static constexpr std::chrono::milliseconds unsaidAgain{500};
  static constexpr unsigned unsaidLooks = 10;
  // What the capture reads now: nothing, the default output's own loopback, or the process loopback, which runs without a device too.
  enum class Capture : uint8_t { none, endpoint, process };
  struct Access {
    std::function<OutputLook(bool whose)> look;           // asks Windows; `whose`: tell the Host's speaker from another device
    std::function<bool()> whose;                          // whether the service has to know that
    std::function<void(const OutputLook&)> tell;          // to the service
    std::function<void(std::optional<bool>)> device;      // SoundOutputs::device
    std::atomic<bool>* seen = nullptr;                    // SoundOutputs::seen, for every run of the stream's capture
  };
  explicit OutputWatch(Access access) : access_(std::move(access)) { if (!access_.seen) access_.seen = &seen_; }
  ~OutputWatch() { try { if (access_.device) access_.device(std::nullopt); } catch (...) { } }
  OutputWatch(const OutputWatch&) = delete;
  OutputWatch& operator=(const OutputWatch&) = delete;

  // Windows said that its default output changed.
  void changed() noexcept { due_ = Time{}; unsaid_ = 0; }
  // On every turn of the capture's loop.
  void tick(Time now, Capture capture) noexcept {
    try {
      const bool whose = access_.whose && access_.whose();
      if (capture != capture_ || whose != whose_) { capture_ = capture; whose_ = whose; due_ = Time{}; }
      if (!due_ || now < *due_) return;
      due_.reset();
      // A capture of the default output is the answer already.
      auto look = capture == Capture::endpoint && !whose ? OutputLook{Output::there, false} : access_.look(whose);
      if (look.now == Output::unknown) { *access_.seen = true; missing_.reset(); due_ = now + slow; say(capture == Capture::endpoint ? std::optional(true) : std::nullopt); return; }
      if (look.now == Output::none || look.now == Output::stopped) {
        if (!missing_ || silent_ != look.now) { missing_ = now; silent_ = look.now; }   // a service that was started says it anew
        const auto wait = look.now == Output::none && *access_.seen ? missingAgainFor : missingFor;
        if (look.now == Output::stopped) *access_.seen = true;
        if (now - *missing_ < wait) { due_ = std::min(now + again, *missing_ + wait); return; }
        due_ = now + slow; say(look.now == Output::none ? std::optional(false) : std::nullopt);
      } else {
        missing_.reset(); *access_.seen = true;
        if (!whose || look.now != Output::there) unsaid_ = 0; else if (++unsaid_ >= unsaidLooks) { unsaid_ = unsaidLooks; look = {Output::other, true}; }
        // Only a capture of the endpoint hears by itself that the device is gone; elsewhere Windows' word of a change is not all that is relied on.
        if (whose && look.now == Output::there) due_ = now + unsaidAgain; else if (capture != Capture::endpoint) due_ = now + slow; else if (whose) due_ = now + whoseAgain;
        // There, and not read (yet): a capture that is being opened again, or that cannot be.
        say(capture == Capture::none ? std::nullopt : std::optional(true));
        if (!whose && !told_) return;                       // a device that was there all the time is nobody's news
      }
      if (told_ == look) return;
      told_ = look; if (access_.tell) access_.tell(look);
    } catch (...) { }
  }

 private:
  Access access_;
  std::optional<Time> due_ = Time{}, missing_;
  std::atomic<bool> seen_{false}; unsigned unsaid_ = 0;
  Output silent_ = Output::unknown; Capture capture_ = Capture::none; bool whose_ = false;
  std::optional<OutputLook> told_;
  void say(std::optional<bool> there) { if (access_.device) access_.device(there); }
};

// --- The journal -------------------------------------------------------------------
// hostAction 313 `stage`.
//  heard       the speaker is plugged in and Windows plays into it. readyMs: since the stream needed it.
//  unplugged   it is gone again. runSeconds: how long it was plugged in; active: Windows played into it; changed: the desktop is
//              not one that needs it any more; items, dropped, stale: how often its sound stood still, for how many ms in all, and for
//              how many of them because the Host itself answered late (SpeakerLost; not there where that is not known).
//  failed      it did not work out (ok false): `cause` is the SpeakerFault, `error` the device's own number of it
//              (hostAction 250 stage speakerFailed), readyMs since the stream needed it.
//  impossible  nothing was plugged in (ok false): `cause` is the SpeakerBar.
enum class SpeakerStage : uint32_t { heard = 1, unplugged = 2, failed = 3, impossible = 4 };
// `cause` of heard: why it was plugged in.
enum class SpeakerWhy : uint32_t { missing = 1, remembered = 2 };
enum class SpeakerFault : uint32_t {
  refused = 1,   // the device did not take the wish
  attach = 2,    // the controller did not plug it in
  late = 3,      // Windows did not take it in time
  silent = 4,    // Windows took it, and has no output all the same
  gone = 5,      // it went away under the stream
};
enum class SpeakerBar : uint32_t {
  driver = 1,    // no USB controller to plug into
  service = 2,   // Windows' sound service does not run
};
// The sound that never played while it was plugged in (speaker_device.hpp SpeakerPace). What is not `ownMs` was lost on the way through
// Windows, as where the controller's own thread, an ordinary one, gets no turn on a busy desktop.
struct SpeakerLost { uint32_t gaps = 0, ms = 0, ownMs = 0; bool operator==(const SpeakerLost&) const = default; };
struct SpeakerRow { SpeakerStage stage{}; uint32_t cause = 0, error = 0, readyMs = 0, runSeconds = 0; bool ok = true, active = false, changed = false; std::optional<SpeakerLost> lost{}; };

// --- The service's rules -----------------------------------------------------------
// What the device says of itself. `failure`: why the last wish could not be carried out, 0 none.
struct SpeakerSeen { bool plugged = false, ready = false; uint32_t failure = 0; };
// Of speaker_device.hpp's SpeakerDevice. While a try runs, nothing is known of a failure yet.
template<class Device> SpeakerSeen speakerSeen(const Device& device) { const bool tried = device.idle(); return {device.plugged(), device.ready(), tried ? device.failure() : 0}; }
// Of the same device, from its last plugging in on: also once it is unplugged.
template<class Device> SpeakerLost speakerLost(const Device& device) {
  const auto counted = device.core().counted(); const auto ms = [](auto value) { return uint32_t(std::clamp<int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(value).count(), 0, UINT32_MAX)); };
  return {counted.gaps, ms(counted.lost), ms(counted.own)};
}

// When the speaker is plugged in and out. Not thread-safe (VirtualSpeaker's lock); it never calls the device itself.
class SpeakerPlan {
 public:
  using Clock = std::chrono::steady_clock;
  using Time = Clock::time_point;
  // Windows may set up its USB audio driver for the first time, and the controller before it. Nothing waits for it.
  static constexpr std::chrono::seconds arriveWithin{120};
  static constexpr std::chrono::seconds heardWithin{30};
  static constexpr std::chrono::seconds proven{60};
  static constexpr std::chrono::milliseconds handOver{2000};
  static constexpr std::chrono::milliseconds arrivePoll{250};
  enum class Work : uint8_t { none, plug, unplug };

  // `supported`: a Windows that can have the speaker at all. On another one (a Windows Server) nothing of it is written.
  explicit SpeakerPlan(bool needed = false, bool supported = true) : needed_(needed), supported_(supported) {}

  // A stream begins; `sound`: its client asked for sound; `asked`: its worker can be told to say whose its output is. Returns whether it
  // is to (the speaker comes from the start on). A worker that cannot be told gets the speaker when it sees itself that there is no device.
  bool begin(Time now, const std::string& id, bool sound, bool asked = true) {
    if (stream_) end(now, stream_->id);
    stream_.emplace(); stream_->id = id; stream_->sound = sound;
    if (!sound || !needed_ || !asked) return false;
    want(now, SpeakerWhy::remembered);
    return true;
  }
  void output(Time now, const std::string& id, const OutputLook& look) {
    if (!stream_ || stream_->id != id || !stream_->sound) return;
    auto& s = *stream_;
    if (look.now != Output::there || look.others) {                      // a device of which Windows does not say what it is says nothing yet
      if (!s.looked) { s.looked = now; s.others = true; }
      s.others = s.others && look.others;
    }
    if (look.now == Output::none && s.last != Output::none) s.noneSince = now;
    s.last = look.now;
    if (look.now == Output::none && !s.wanted) want(now, SpeakerWhy::missing);
    if (look.now == Output::stopped && !std::exchange(s.stopped, true)) say({SpeakerStage::impossible, uint32_t(SpeakerBar::service), 0, 0, 0, false});
    if (look.now == Output::own && s.wanted && !s.over && !std::exchange(s.heard, true)) { played_ = true; say({SpeakerStage::heard, uint32_t(s.why), 0, ms(now - s.wantedAt)}); }
  }
  void end(Time now, const std::string& id) {
    if (!stream_ || stream_->id != id) return;
    const Stream s = *stream_; stream_.reset();
    if (needed_ && s.sound && s.looked && s.others && now - *s.looked >= proven) { needed_ = false; memory_ = false; forgotten_ = in_; }
    if (in_ && needed_ && !s.over) leaveAt_ = now + handOver; else leaveAt_.reset();
  }

  Work work(Time now) const {
    if (!in_) return stream_ && stream_->wanted && !stream_->over ? Work::plug : Work::none;
    if (stream_) return stream_->wanted && !stream_->over ? Work::none : Work::unplug;
    return !leaveAt_ || now >= *leaveAt_ ? Work::unplug : Work::none;
  }
  // Whether the worker itself has seen that there is no device. Where nobody has (a remembered desktop), Windows' sound service has to
  // run before anything is plugged in; where it does not, the wish is dropped, and the worker's word decides once it does.
  bool told() const { return stream_ && stream_->last == Output::none; }
  void dropped() { if (stream_ && !told()) stream_->wanted = false; }
  // Work::plug was carried out. `possible`: there is a controller to plug into; `taken`: the device took the wish.
  void plugged(Time now, bool possible, bool taken) {
    if (!possible) { if (stream_) { stream_->over = true; say({SpeakerStage::impossible, uint32_t(SpeakerBar::driver), 0, 0, 0, false}); } return; }
    if (!std::exchange(needed_, true)) memory_ = true;
    if (!taken) { fail(now, SpeakerFault::refused, 0); return; }
    in_ = true; ready_ = false; failed_ = false; played_ = false; forgotten_ = false; inAt_ = now; leaveAt_.reset();
  }
  void unplugged(Time now, std::optional<SpeakerLost> lost = std::nullopt) {
    if (!in_) return;
    if (!failed_) say({SpeakerStage::unplugged, 0, 0, 0, uint32_t(std::clamp<int64_t>(std::chrono::duration_cast<std::chrono::seconds>(now - inAt_).count(), 0, UINT32_MAX)), true, played_, forgotten_, lost});
    in_ = failed_ = forgotten_ = false; leaveAt_.reset();
  }
  // Plugged in, or on its way: the device is asked (seen) on every pass.
  bool in() const { return in_; }
  void seen(Time now, const SpeakerSeen& device) {
    if (!in_ || failed_) return;
    if (!ready_) {
      if (device.failure) { fail(now, SpeakerFault::attach, device.failure); return; }
      if (!device.ready) { if (now - inAt_ >= arriveWithin) fail(now, SpeakerFault::late, 0); return; }
      ready_ = true; readyAt_ = now;
    }
    if (!device.plugged) fail(now, SpeakerFault::gone, 0);
    else if (silentAt() && now >= *silentAt()) fail(now, SpeakerFault::silent, 0);
  }
  // When the next pass is due without anything new; nothing: only when something happens.
  std::optional<Time> wake(Time now) const {
    if (!in_ || failed_) return std::nullopt;
    if (!stream_) return leaveAt_;
    return !ready_ ? std::optional(now + arrivePoll) : silentAt();
  }

  bool needed() const { return needed_; }
  bool unwritten() const { return !rows_.empty() || memory_.has_value(); }
  std::vector<SpeakerRow> takeRows() { return std::exchange(rows_, {}); }
  // The memory changed: what the file has to say from now on.
  std::optional<bool> takeMemory() { return std::exchange(memory_, std::nullopt); }

 private:
  struct Stream {
    std::string id; bool sound = false;
    bool wanted = false, over = false, heard = false, stopped = false;   // over: no speaker (any more) for this stream
    SpeakerWhy why{}; Time wantedAt{};
    std::optional<Time> looked; bool others = false;                     // the first look, and whether another device was in every one
    Output last = Output::unknown; Time noneSince{};
  };
  std::optional<Stream> stream_;
  bool needed_ = false, supported_ = true, in_ = false, ready_ = false, failed_ = false, played_ = false, forgotten_ = false;
  Time inAt_{}, readyAt_{}; std::optional<Time> leaveAt_;
  std::vector<SpeakerRow> rows_; std::optional<bool> memory_;

  static uint32_t ms(Clock::duration value) { return uint32_t(std::clamp<int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(value).count(), 0, UINT32_MAX)); }
  void say(SpeakerRow row) { if (supported_ || row.stage != SpeakerStage::impossible) rows_.push_back(row); }
  void want(Time now, SpeakerWhy why) {
    stream_->wanted = true; stream_->why = why; stream_->wantedAt = now; leaveAt_.reset();
    // Still plugged in from the stream before: taken over, and needed after all where that one had it forgotten.
    if (in_) { if (!std::exchange(needed_, true)) memory_ = true; forgotten_ = false; }
  }
  // Windows has the speaker and says that it has no output: how long that may stand.
  std::optional<Time> silentAt() const {
    if (!stream_ || stream_->last != Output::none) return std::nullopt;
    return std::max(stream_->noneSince, readyAt_) + heardWithin;
  }
  void fail(Time now, SpeakerFault fault, uint32_t error) {
    failed_ = in_; leaveAt_.reset();
    if (!stream_ || !stream_->wanted) return;                            // it was only still there for the stream before
    stream_->over = true;
    say({SpeakerStage::failed, uint32_t(fault), error, ms(now - stream_->wantedAt), 0, false});
  }
};

// The service's speaker: the plan above, carried out on a thread of its own, which is made when there is first something to do or to write. No call
// waits for the device. Thread-safe.
class VirtualSpeaker {
 public:
  using Clock = SpeakerPlan::Clock;
  struct Access {
    std::function<bool()> audible;                         // Windows' sound service runs
    std::function<bool()> possible, plug;                  // plug returns at once
    std::function<void()> unplug;                          // it is gone when this returns
    std::function<SpeakerSeen()> seen;
    std::function<bool()> load;                            // whether this desktop needed the speaker before
    std::function<void(bool)> save;
    std::function<void(const SpeakerRow&)> record;
    std::function<bool()> supported;                       // asked once; not set: it is
    std::function<SpeakerLost()> lost;                     // asked once it is unplugged; not set: not known
  };
  explicit VirtualSpeaker(Access access) : access_(std::move(access)), plan_(call(access_.load, false), call(access_.supported, true)) {}
  ~VirtualSpeaker() { stop(); }
  VirtualSpeaker(const VirtualSpeaker&) = delete;
  VirtualSpeaker& operator=(const VirtualSpeaker&) = delete;

  // One stream, from before its display is prepared until its worker is gone. begin: whether the worker is to say whose its output
  // is (speakerWhoseMessage).
  bool begin(const std::string& id, bool sound, bool asked = true) noexcept { return input([&](auto now) { return plan_.begin(now, id, sound, asked); }); }
  void output(const std::string& id, const OutputLook& look) noexcept { (void)input([&](auto now) { plan_.output(now, id, look); return true; }); }
  void end(const std::string& id) noexcept { (void)input([&](auto now) { plan_.end(now, id); return true; }); }
  // The service stops: the speaker is gone when this returns, and no later stream gets it.
  void stop() noexcept {
    std::thread thread;
    { std::lock_guard lock(mutex_); if (stopped_) return; stopped_ = true; thread = std::move(thread_); }
    wake_.notify_all();
    if (thread.joinable()) thread.join();
    std::unique_lock lock(mutex_);
    if (plan_.in()) { call(access_.unplug); plan_.unplugged(Clock::now(), lost()); }
    write(lock);
  }
  // Tests: whether a thread was ever needed, and whether the speaker is in or on its way.
  bool threaded() const { std::lock_guard lock(mutex_); return thread_.joinable(); }
  bool in() const { std::lock_guard lock(mutex_); return plan_.in(); }

 private:
  Access access_;
  mutable std::mutex mutex_; std::condition_variable wake_; std::thread thread_;
  SpeakerPlan plan_;
  bool stopped_ = false, changed_ = false;

  template<class R> static R call(const std::function<R()>& run, R otherwise) { try { return run ? run() : otherwise; } catch (...) { return otherwise; } }
  static void call(const std::function<void()>& run) { try { if (run) run(); } catch (...) { } }
  std::optional<SpeakerLost> lost() const { try { return access_.lost ? std::optional(access_.lost()) : std::nullopt; } catch (...) { return std::nullopt; } }
  template<class Act> bool input(Act&& act) noexcept {
    try {
      std::lock_guard lock(mutex_);
      if (stopped_) return false;
      const auto now = Clock::now(); const bool answer = act(now);
      if (!thread_.joinable() && (plan_.work(now) != SpeakerPlan::Work::none || plan_.unwritten())) thread_ = std::thread([this] { run(); });
      changed_ = true; wake_.notify_all();
      return answer;
    } catch (...) { return false; }
  }
  // Rows and the file are written without the lock.
  void write(std::unique_lock<std::mutex>& lock) {
    const auto rows = plan_.takeRows(); const auto memory = plan_.takeMemory();
    if (rows.empty() && !memory) return;
    lock.unlock();
    if (memory && access_.save) try { access_.save(*memory); } catch (...) { }
    if (access_.record) for (const auto& row : rows) try { access_.record(row); } catch (...) { }
    lock.lock();
  }
  void run() noexcept {
    std::unique_lock lock(mutex_);
    while (!stopped_) {
      changed_ = false;
      if (plan_.in()) { lock.unlock(); const auto seen = call(access_.seen, SpeakerSeen{}); lock.lock(); if (stopped_) break; plan_.seen(Clock::now(), seen); }
      const auto work = plan_.work(Clock::now());
      if (work == SpeakerPlan::Work::plug) {
        const bool told = plan_.told();
        lock.unlock(); const bool audible = told || call(access_.audible, false), possible = audible && call(access_.possible, false), taken = possible && call(access_.plug, false); lock.lock();
        if (audible) plan_.plugged(Clock::now(), possible, taken); else plan_.dropped();
      } else if (work == SpeakerPlan::Work::unplug) {
        lock.unlock(); call(access_.unplug); const auto missed = lost(); lock.lock();
        plan_.unplugged(Clock::now(), missed);
      }
      write(lock);
      if (work != SpeakerPlan::Work::none || stopped_) continue;
      const auto ready = [this] { return stopped_ || changed_; };
      if (const auto due = plan_.wake(Clock::now())) wake_.wait_until(lock, *due, ready); else wake_.wait(lock, ready);
    }
  }
};
// The service's one (set while the service runs; null otherwise).
inline std::atomic<VirtualSpeaker*>& serviceVirtualSpeaker() { static std::atomic<VirtualSpeaker*> speaker{nullptr}; return speaker; }

// One stream's hold on it, on the service's thread of that stream: whatever way that thread goes, the stream is over.
class SpeakerStream {
 public:
  SpeakerStream(std::string id, bool sound, bool asked) : id_(std::move(id)) { if (auto* speaker = serviceVirtualSpeaker().load()) whose_ = speaker->begin(id_, sound, asked); }
  ~SpeakerStream() { if (auto* speaker = serviceVirtualSpeaker().load()) speaker->end(id_); }
  SpeakerStream(const SpeakerStream&) = delete;
  SpeakerStream& operator=(const SpeakerStream&) = delete;
  bool whose() const { return whose_; }
 private:
  std::string id_; bool whose_ = false;
};
}  // namespace host
