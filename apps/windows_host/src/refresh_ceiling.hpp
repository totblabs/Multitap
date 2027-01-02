#pragma once
// refresh-ceiling-v1 (hostAction 279): the highest frame rate the Host says its encoder takes ("maxStreamFps").
//
// The Host learns that rate by opening the configured encoder at the sizes of its displays (stream_refresh.hpp,
// supportedRate), which it does only while no stream runs. The rule before this one answered 60 whenever it had no
// answer for exactly the sizes it was asked about, and that was the case
//   - for as long as a stream ran at a size the last idle moment had not seen (every resize of a stream),
//   - after a service start, until the first measurement was through, and for the whole stream when a viewer came
//     back before that (every Host update with someone connected),
//   - while a measurement ran, and for two minutes after one that failed.
// The server grants a connection, and the app asks a resize, at no more than the last value the Host told. So a
// viewer on a 120 or 240 Hz screen got 60 pictures a second for the rest of that connection.
//
// The rule here: what was measured last for the encoder choice stays the answer until another measurement replaces
// it. It is kept across a service start in a file, beside the encoder's cards it was measured on, and a file whose
// cards are not the present ones is not used. Only when nothing is known of this choice is the answer 60.
// An answer measured at another size can be too high for the size of a stream. The session worker then finds the
// rate its encoder takes at its own size when it opens it (media.cpp), as it did before for a stream that began
// larger than the idle display.
//
// Rows (hostAction 279; `expected` is the rate told from then on, 0 when none is known and 60 is told):
//   stage 1  a service start took the saved answer
//   stage 2  a measurement finished; `stale` is the rate told before it (0: none). Written for the first one after
//            a service start and for every one that changed the answer
//   stage 3  a measurement failed (ok false); written once until one succeeds. Also when the encoder's cards are
//            gone from a Host that had an answer: 60 is told from then on
//   stage 4  a stream began while a measurement ran, which ended it
//   stage 5  the pictures of a stream came from a Host's AMD card, or no longer do (coded, below); `stale` as in stage 2
// Pure: the caller's clock, and the encoder, the file and the journal behind functions.
#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace host {
inline constexpr uint32_t refreshCeilingAction = 279;

class RefreshCeiling {
 public:
  using Shapes = std::vector<std::pair<int, int>>;
  // The encoder choice as configured: the backend rule and, when one card is named, that card.
  struct Key { int mode = 0; std::optional<uint64_t> adapter; bool operator==(const Key&) const = default; };
  // What a service start may take over: the backend rule, the cards the choice resolved to, and the answer.
  struct Saved { int mode = 0; std::string adapters; int rate = 0; bool operator==(const Saved&) const = default; };
  // `absent`: the choice resolves to no card now, so there was nothing to measure. That is the everyday state of a
  // Host without a graphics card and no failure: asked again later, and no row.
  struct Answer { int rate = 60; std::string adapters; bool absent = false; };
  // One measurement in flight. take() throws when it did not get an answer.
  struct Job {
    virtual ~Job() = default;
    virtual bool ready() = 0;
    virtual Answer take() = 0;
    virtual void cancel() = 0;
    virtual bool cancelled() const = 0;
  };
  struct Hooks {
    std::function<std::unique_ptr<Job>(const Key&, const Shapes&)> start;
    // The cards the choice resolves to now, as the measurement names them; empty when there is none.
    std::function<std::string(const Key&)> adapters;
    std::function<std::optional<Saved>()> load;
    std::function<void(const Saved&)> save;
    std::function<void(uint32_t stage, bool ok, int rate, int previous)> record;
  };
  static constexpr int floor = 60, top = 240;
  // A saved answer is told at once; the measurement that checks it waits this long, so that a viewer who comes back
  // right after a service start does not meet it.
  static constexpr int64_t confirmDelayMs = 60000;
  // After a failed measurement: the wait with an answer in hand, and the first wait without one (doubling up to
  // the other).
  static constexpr int64_t retryMs = 120000, firstRetryMs = 15000;

  explicit RefreshCeiling(Hooks hooks) : hooks_(std::move(hooks)) {}

  // amf-rate-v1: a Host whose only cards are AMD's is not measured: its service opens no encoder, and asks none again that
  // fails (amf-open-v1). What such a card does, the first stream shows (coded): once its pictures come from the card, this is
  // told, and kept across a service start as a measured rate is. A larger picture is opened at less (askedRate,
  // gpu_h264_amf_policy.hpp). With a card of another vendor the answer is that card's, as it was before.
  static constexpr int amdTop = 120;
  // `adapters`: the cards of a choice as the measurement names them. Whether there is none but AMD's.
  static bool onlyAmd(std::string_view adapters) {
    if (adapters.empty()) return false;
    for (;;) {
      if (adapters.substr(0, 5) != "1002:") return false;
      const auto next = adapters.find(';'); if (next == std::string_view::npos) return true;
      adapters.remove_prefix(next + 1);
    }
  }
  // The highest rate the encoder takes. `accepts(fps)`: whether a card coded a picture at that rate.
  template<class Accepts> static int highest(Accepts&& accepts) {
    if (accepts(top)) return top;
    int low = floor, high = top - 1;
    while (low < high) {
      const int middle = (low + high + 1) / 2;
      if (accepts(middle)) low = middle; else high = middle - 1;
    }
    return low;
  }

  // The saved answer as one line, {"schema":1,"mode":2,"adapters":"10de:1b38:0a1b2c3d","rate":113}, and its
  // reader, which takes exactly what the writer makes and nothing else.
  static std::string bytes(const Saved& saved) {
    return "{\"schema\":1,\"mode\":" + std::to_string(saved.mode) + ",\"adapters\":\"" + saved.adapters + "\",\"rate\":" + std::to_string(saved.rate) + "}";
  }
  static std::optional<Saved> parse(std::string_view text) {
    const auto take = [&](std::string_view part) {
      if (text.substr(0, part.size()) != part) return false;
      text.remove_prefix(part.size()); return true;
    };
    const auto number = [&](int low, int high) -> std::optional<int> {
      int value = 0, digits = 0;
      while (!text.empty() && text[0] >= '0' && text[0] <= '9' && digits < 4) {
        if (digits == 1 && value == 0) return {};
        value = value * 10 + (text[0] - '0'); text.remove_prefix(1); ++digits;
      }
      if (!digits || value < low || value > high) return {};
      return value;
    };
    Saved saved;
    if (!take("{\"schema\":1,\"mode\":")) return {};
    if (const auto mode = number(1, 4)) saved.mode = *mode; else return {};
    if (!take(",\"adapters\":\"")) return {};
    const auto end = text.find_first_not_of("0123456789abcdef:;");
    if (end == std::string_view::npos || end == 0 || end > 128) return {};
    saved.adapters = std::string(text.substr(0, end)); text.remove_prefix(end);
    if (!take("\",\"rate\":")) return {};
    if (const auto rate = number(floor, top)) saved.rate = *rate; else return {};
    if (text != "}") return {};
    return saved;
  }

  // The rate to tell now. `idle`: no stream runs, so a measurement may start.
  int maximum(const Key& key, const Shapes& shapes, bool idle, int64_t nowMs) {
    if (!restored_) { restored_ = true; restore(key, nowMs); }
    collect(nowMs);
    if (known_ && !(knownKey_ == key)) known_.reset();
    const bool fresh = !tried_ || !(triedKey_ == key) || triedShapes_ != shapes;
    if (idle && !job_ && hooks_.start && nowMs >= notBeforeMs_ && (fresh || (retry_ && nowMs >= retryAtMs_))) {
      // A size or a choice not tried yet is no repeat of the failure before it.
      if (fresh) failures_ = 0;
      tried_ = true; triedKey_ = key; triedShapes_ = shapes; retry_ = false;
      try { job_ = hooks_.start(key, shapes); } catch (...) { job_.reset(); }
      if (!job_) failed(nowMs, true);
    }
    return known_.value_or(floor);
  }

  // A stream begins: the encoder is the stream's.
  void yieldToStream() { if (job_) job_->cancel(); }

  // Who coded the pictures of a stream: an AMD card, or the processor because the card did not. Asks for the cards only when
  // that changes the answer, so a stream like the one before it costs nothing.
  void coded(const Key& key, bool card) {
    if (card == (told(key) >= amdTop)) return;
    if (!card && shown_.empty()) return;
    std::string present;
    try { if (hooks_.adapters) present = hooks_.adapters(key); } catch (...) { return; }
    if (!onlyAmd(present)) return;
    const int previous = told(key), rate = card ? amdTop : floor;
    known_ = rate; knownKey_ = key; shown_ = card ? present : std::string();
    record(5, true, rate, previous);
    keep({key.mode, present, rate});
  }

  bool measuring() const { return job_ != nullptr; }

 private:
  void restore(const Key& key, int64_t nowMs) {
    std::optional<Saved> saved;
    try { if (hooks_.load) saved = hooks_.load(); } catch (...) { return; }
    if (!saved || saved->mode != key.mode || saved->adapters.empty() || saved->rate <= floor || saved->rate > (onlyAmd(saved->adapters) ? amdTop : top)) return;
    std::string present;
    try { if (hooks_.adapters) present = hooks_.adapters(key); } catch (...) { return; }
    if (present != saved->adapters) return;
    known_ = saved->rate; knownKey_ = key; saved_ = saved; notBeforeMs_ = nowMs + confirmDelayMs;
    if (onlyAmd(present)) shown_ = present;
    record(1, true, saved->rate, 0);
  }

  void collect(int64_t nowMs) {
    if (!job_ || !job_->ready()) return;
    const auto job = std::move(job_);
    Answer answer;
    try { answer = job->take(); }
    catch (...) {
      if (job->cancelled()) { retry_ = true; retryAtMs_ = nowMs; record(4, true, told(triedKey_), 0); }
      else failed(nowMs, true);
      return;
    }
    if (answer.absent) {
      const bool had = told(triedKey_) != 0;
      if (had) known_.reset();
      failed(nowMs, had);
      return;
    }
    const int previous = told(triedKey_);
    // Cards that are all AMD's were asked nothing: what a stream has shown of the same ones stays.
    const int rate = !shown_.empty() && shown_ == answer.adapters ? amdTop : std::clamp(answer.rate, floor, top);
    known_ = rate; knownKey_ = triedKey_; failures_ = 0;
    if (!measured_ || failing_ || rate != previous) record(2, true, rate, previous);
    measured_ = true; failing_ = false;
    keep({triedKey_.mode, answer.adapters, rate});
  }

  void keep(const Saved& next) {
    if (!hooks_.save || next.adapters.empty() || (saved_ && *saved_ == next)) return;
    try { hooks_.save(next); saved_ = next; } catch (...) { }
  }

  // No answer this time: when to ask again, and the row (once until an answer comes).
  void failed(int64_t nowMs, bool row) {
    int64_t wait = retryMs;
    if (!told(triedKey_)) { wait = firstRetryMs; for (int i = 0; i < failures_ && wait < retryMs; ++i) wait *= 2; }
    ++failures_; retry_ = true; retryAtMs_ = nowMs + wait;
    if (row && !failing_) { failing_ = true; record(3, false, told(triedKey_), 0); }
  }

  // What is told for this choice: 0 when nothing is known of it.
  int told(const Key& key) const { return known_ && knownKey_ == key ? *known_ : 0; }
  void record(uint32_t stage, bool ok, int rate, int previous) const { try { if (hooks_.record) hooks_.record(stage, ok, rate, previous); } catch (...) { } }

  Hooks hooks_;
  std::optional<int> known_; Key knownKey_;
  std::optional<Saved> saved_;
  std::string shown_;  // the cards, all AMD's, that a stream has shown to code its pictures; empty: none
  // The measurement in flight is of triedKey_ at triedShapes_: none starts while one runs.
  std::unique_ptr<Job> job_;
  bool restored_ = false, tried_ = false, retry_ = false, measured_ = false, failing_ = false;
  Key triedKey_; Shapes triedShapes_;
  int64_t notBeforeMs_ = 0, retryAtMs_ = 0;
  int failures_ = 0;
};
}
