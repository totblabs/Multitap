#pragma once
// sound-over-size-v1: the sound of a session goes on while its picture changes its size.
// A new size is a new stream run (epoch-v1): the worker stops the capture of the picture, Windows gives the display its new
// mode, and a new capture and encoder start. The sound used to stop and start with them, so the desktop was silent from
// the client's request to the first picture of the new size. The capture of the sound has nothing to do with the
// display, so it stays open here:
//  - keep(): a change of the size begins. The sound goes on in the epoch the client has now (an app takes it over UDP
//    until the new stream.info; over the WebSocket the relay drops it, as before).
//  - turn(): right before the new stream.info. The same capture goes on in the new epoch, on the new stream's time base:
//    the loop (Loopback::run) takes the turn between two packets of the device, moves its times by the difference and
//    begins the Opus stream and its numbers anew, as a new stream does. No sound is captured twice or left out.
//  - From there to the first key frame of that epoch nobody takes sound yet (the relay and the apps drop it). It waits
//    here, the newest 40 ms of it, and leaves right behind that key frame: as much as an app gathers before it
//    plays, so it plays at once and no later than ever.
// A first start of a stream is the same without the first step. Everything else that ends a stream ends its sound.
// The device, its loop and its records are as before (audio_capture_control.hpp); only WASAPI lives longer, nothing of the
// graphics card does.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace host {
// What the capture's loop asks and tells on its way.
class SoundTurns {
 public:
  using Clock = std::chrono::steady_clock;
  virtual ~SoundTurns() = default;
  // Before each packet of the device: the time base its sound counts from, from now on; nothing while it stays the same.
  virtual std::optional<Clock::time_point> take() = 0;
  // Whether a device is being captured.
  virtual void device(bool there) = 0;
};

class StreamSound {
 public:
  using Clock = SoundTurns::Clock;
  using Bytes = std::vector<uint8_t>;
  using Send = std::function<void(Bytes)>;
  // What an app gathers before it plays (audio_jitter.h, min_target; AndroidAudioJitter.kt).
  static constexpr int64_t waitingUs = 40000;
  // No key frame for so long after the turn: the sound goes on without it, as it did before.
  static constexpr std::chrono::milliseconds keyFrameMost{1000};
  // A kept sound whose stream does not come back is not sent any more; the session's end stops its capture.
  static constexpr std::chrono::seconds keptMost{30};
  // What has to be the same for a capture to go on in the next stream.
  struct Form { std::string session; bool opus = false, mute = false; bool operator==(const Form&) const = default; };

  // One capture, on a thread of its own.
  class Line final : public SoundTurns {
   public:
    Line(Form form, bool opus, Clock::time_point beginning, const Send& send) : form_(std::move(form)), opus_(opus), beginning_(beginning), send_(send) {}
    std::atomic<bool>& stopping() { return stop_; }
    // The capture's thread: whether Windows gave it a device. Once; what comes later is device().
    void opened(bool there) { { std::lock_guard lock(mutex_); opened_ = true; } device(there); wake_.notify_all(); }
    // Waits for the first turn. False: told to stop before.
    bool begins() { std::unique_lock lock(mutex_); wake_.wait(lock, [this] { return stop_ || next_; }); return !stop_; }
    std::optional<Clock::time_point> take() override {
      if (!turning_) return std::nullopt;
      std::lock_guard lock(mutex_); turning_ = false; if (!next_) return std::nullopt;
      const auto next = std::exchange(next_, std::nullopt); epoch_ = next->epoch; beginning_ = next->beginning; return beginning_;
    }
    void device(bool there) override { if (there) had_ = true; there_ = there; }
    // A packet of the capture (a whole media packet), in order.
    void out(Bytes packet) {
      std::lock_guard lock(mutex_);
      // Between the turn and the loop's taking it: of the old stream run, which the client has left.
      if (next_ || stop_ || packet.size() < 12) return;
      const auto now = Clock::now();
      if (keptAt_ && now - *keptAt_ > keptMost) return;
      packet[2] = uint8_t(epoch_); packet[3] = uint8_t(epoch_ >> 8);
      if (waiting_ && now - turnedAt_ <= keyFrameMost) {
        heldUs_ += lengthUs(packet); held_.push_back(std::move(packet));
        while (heldUs_ - lengthUs(held_.front()) >= waitingUs) { heldUs_ -= lengthUs(held_.front()); held_.pop_front(); }
        return;
      }
      if (waiting_) release();
      send_(std::move(packet));
    }
   private:
    friend class StreamSound;
    struct Turn { Clock::time_point beginning; uint16_t epoch; };
    int64_t lengthUs(const Bytes& packet) const { return opus_ ? 10000 : int64_t(packet.size() - 12) / 4 * 1000000 / 48000; }
    void release() { waiting_ = false; heldUs_ = 0; for (auto& packet : std::exchange(held_, {})) send_(std::move(packet)); }
    void turn(Clock::time_point beginning, uint16_t epoch) {
      { std::lock_guard lock(mutex_); next_ = Turn{beginning, epoch}; turning_ = true; waiting_ = true; turnedAt_ = Clock::now(); keptAt_.reset(); held_.clear(); heldUs_ = 0; }
      wake_.notify_all();
    }
    void keyFrame(uint16_t epoch) { std::lock_guard lock(mutex_); if (waiting_ && (next_ ? next_->epoch : epoch_) == epoch) release(); }
    void kept() { std::lock_guard lock(mutex_); keptAt_ = Clock::now(); }
    void halt() { { std::lock_guard lock(mutex_); stop_ = true; } wake_.notify_all(); }
    // Whether there is sound to speak of; waits for the first answer of Windows, and for a device that is being opened anew. Where there never was one, nothing is waited for.
    bool available(std::chrono::milliseconds most) {
      std::unique_lock lock(mutex_); if (!wake_.wait_for(lock, most, [this] { return opened_ || stop_; }) || !opened_) return false; lock.unlock();
      for (const auto end = Clock::now() + std::min(most, adopted_ && had_ ? reopening : std::chrono::milliseconds(0)); !there_ && Clock::now() < end;) std::this_thread::sleep_for(std::chrono::milliseconds(5));
      return there_;
    }
    static constexpr std::chrono::milliseconds reopening{300};
    const Form form_; const bool opus_;
    std::atomic<bool> stop_{false}, there_{false}, had_{false}, turning_{false}, ended_{false}; bool adopted_ = false;
    std::mutex mutex_; std::condition_variable wake_;  // guard what follows
    bool opened_ = false, waiting_ = false; std::optional<Clock::time_point> keptAt_;
    Clock::time_point beginning_, turnedAt_{}; uint16_t epoch_ = 0; std::optional<Turn> next_;
    std::deque<Bytes> held_; int64_t heldUs_ = 0;
    const Send& send_;
  };

  explicit StreamSound(Send send) : send_(std::move(send)) {}
  ~StreamSound() { stop(); }
  StreamSound(const StreamSound&) = delete;
  StreamSound& operator=(const StreamSound&) = delete;

  // The picture's size changes: the capture that runs outlives this stream. Before the stream is told to stop.
  void keep() { std::lock_guard lock(mutex_); if (line_ && !line_->ended_ && !line_->stop_) { kept_ = true; line_->kept(); } }
  // A stream of `session` starts: whether a sound was kept for it, which its adopt() takes. From here on that sound ends
  // with this stream, adopted or not.
  bool offer(const std::string& session) { std::lock_guard lock(mutex_); offered_ = std::exchange(kept_, false) && line_ && line_->form_.session == session; return offered_; }
  // Whether the sound that was kept is this stream's. If not, it has ended now.
  bool adopt(const Form& form) {
    { std::lock_guard lock(mutex_);
      if (std::exchange(offered_, false) && line_ && !line_->ended_ && !line_->stop_ && line_->form_ == form) { line_->adopted_ = true; return true; } }
    stop(); return false;
  }
  // A new capture: `body(line)` is its thread. `opus`: its packets are Opus frames of 10 ms.
  template <class Body> void start(Form form, bool opus, Clock::time_point beginning, Body body) {
    stop();
    auto line = std::make_shared<Line>(std::move(form), opus, beginning, send_);
    std::lock_guard lock(mutex_); kept_ = offered_ = false; line_ = line;
    thread_ = std::thread([line, body = std::move(body)]() mutable { body(*line); line->ended_ = true; line->opened(line->there_); });
  }
  bool opus() { const auto line = now(); return line && line->opus_; }
  bool available(std::chrono::milliseconds most) { const auto line = now(); return line && line->available(most); }
  // Right before the stream.info of this epoch.
  void turn(uint16_t epoch, Clock::time_point beginning) { if (const auto line = now()) line->turn(beginning, epoch); }
  // Right behind a key frame of this epoch, on the thread that sent it.
  void keyFrame(uint16_t epoch) { if (const auto line = now()) line->keyFrame(epoch); }
  // Nothing of it is sent from here on; its thread is waited for later (stop). Not where it is kept for the next stream.
  void hush() { std::lock_guard lock(mutex_); if (line_ && !kept_) line_->halt(); }
  // A stream that ended: its sound ends with it, unless it is kept.
  void streamEnded() { { std::lock_guard lock(mutex_); if (kept_) return; } stop(); }
  void stop() {
    std::shared_ptr<Line> line; std::thread thread;
    { std::lock_guard lock(mutex_); line = std::move(line_); thread = std::move(thread_); kept_ = offered_ = false; }
    if (line) line->halt();
    if (thread.joinable()) thread.join();
  }

 private:
  std::shared_ptr<Line> now() { std::lock_guard lock(mutex_); return line_; }
  const Send send_;
  std::mutex mutex_; std::shared_ptr<Line> line_; std::thread thread_; bool kept_ = false, offered_ = false;
};
}
