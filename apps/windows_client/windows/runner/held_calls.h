#ifndef MULTITAP_HELD_CALLS_H_
#define MULTITAP_HELD_CALLS_H_
#include <chrono>
#include <cstdint>
#include <string_view>

namespace multitap {
// One thread draws every window of the app, runs its Dart code and answers its
// channels. What holds it for long leaves all windows standing still. This
// keeps the longest such time since the last reading and what it was spent on;
// the records carry it (heldCallMs, heldCall, heldMessage).
//  - A span is one window message (the app's message loop) or, inside it, one
//    call of a channel. The call tells more than the message around it, so a
//    message is told only for time its calls did not take.
//  - A message that ran a loop of its own (a window being moved or sized, an
//    open menu or message box) held nothing: Modal().
// Used by that one thread only.
class HeldCalls {
 public:
  static constexpr int64_t kHeldMs = 250;
  // The numbers are in the records: never changed, only added to. 1 to 9: the media channel's calls.
  enum Kind : int { kNone = 0, kMediaStart = 1, kMediaStartTracks, kMediaStop, kMediaPrepare, kMediaPush, kMediaStats, kMediaCapture, kMediaReleaseHeld, kMediaOther,
    kMessage = 10, kSessionWindows = 20, kCredentials, kClipboard, kDrive, kUsb, kNotice, kPaste, kPrint, kClose, kWindow, kInput, kTray, kRelativeMouse };
  static int Media(std::string_view method) {
    return method == "start" ? kMediaStart : method == "startTracks" ? kMediaStartTracks : method == "stop" ? kMediaStop : method == "prepareDecoder" ? kMediaPrepare :
      method == "push" ? kMediaPush : method == "stats" ? kMediaStats : method == "capture" ? kMediaCapture : method == "releaseHeld" ? kMediaReleaseHeld : kMediaOther;
  }
  struct Longest { int64_t ms = 0; int kind = kNone; uint32_t message = 0; };
  static HeldCalls& Get() { static HeldCalls calls; return calls; }
  Longest Take() { const Longest value = longest_; longest_ = {}; return value; }
  // The message being handled runs a message loop of its own.
  void Modal() { modal_ = true; }

  class Span {
   public:
    explicit Span(int kind, uint32_t message = 0, HeldCalls& calls = Get()) : calls_(calls), kind_(kind), message_(message), outer_(calls.inside_) {
      calls_.inside_ = 0;
      if (kind_ == kMessage) calls_.modal_ = false;
    }
    ~Span() {
      const int64_t ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began_).count();
      const int64_t own = ms - calls_.inside_;
      if (own >= kHeldMs && !calls_.modal_ && own > calls_.longest_.ms) calls_.longest_ = {own, kind_, message_};
      calls_.inside_ = outer_ + ms;
    }
    Span(const Span&) = delete;
    Span& operator=(const Span&) = delete;

   private:
    HeldCalls& calls_;
    const int kind_;
    const uint32_t message_;
    const int64_t outer_;  // what spans beside this one took so far
    const std::chrono::steady_clock::time_point began_ = std::chrono::steady_clock::now();
  };

 private:
  Longest longest_;
  int64_t inside_ = 0;  // time of the spans that ended inside the current one
  bool modal_ = false;
};
}  // namespace multitap
#endif
