#pragma once
// direct-present-v1: a stream's pictures handed straight to Windows.
//
// Flutter draws the whole window again for every picture (into a target with
// four samples a pixel, resolved and copied to the window), so on weak graphics
// a large, fast screen costs more than decoding does. While nothing but the
// picture is to be seen, this window's pictures go into a DirectComposition
// swap chain that lies over the Flutter view instead: one copy each, and
// Flutter draws nothing at all. The pointer, the keyboard and dropped files
// still meet the Flutter view below. The session toolbar, folded or open, is
// the one thing over the picture that stays: Dart hands its image over
// (premultiplied, with its shadow) and it lies above the picture.
//
// Dart decides when the picture is uncovered (lib/ui/direct_picture.dart).
// Anything else - a menu, a notice, another size - is Flutter's: it is asked to
// draw the newest picture first, and only then this one is taken away, so the
// window never shows an old picture. Any failure does the same for good, but
// not a graphics card that went away (it was reset, its driver was replaced):
// then the next picture that is uncovered, of the next stream as a rule, comes
// here again.
#include "remote_decoder.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
struct ID3D11Device;
struct IDXGIAdapter;

namespace multitap {
class DirectPicture {
 public:
  // The stream whose pictures are shown. Every function may be called from the
  // presenting thread at any time until Leave/Close has let go of the source,
  // and co-owns what it touches.
  struct Source {
    // The next picture to show, by the rules of the engine's queue; null: nothing new. `newest`: the newest again.
    std::function<std::shared_ptr<DecodedFrame>(bool newest)> take;
    // The newest picture, without taking anything from the queue.
    std::function<std::shared_ptr<DecodedFrame>()> look;
    // Set: an event to signal when a picture waits, instead of asking Flutter. Null: Flutter again, which is asked at once.
    std::function<void(void* came)> route;
    // Asks Flutter for the newest picture, and how many pictures it has taken so far.
    std::function<void()> ask;
    std::function<uint64_t()> flutterTakes;
    // Flutter's texture of this stream is let go of: it will take none any more.
    std::function<bool()> gone;
    // A picture was handed over: what the copy took.
    std::function<void(double ms)> shown;
    // Where pictures of the CPU path are uploaded (null: the default adapter).
    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
  };
  struct Image { std::vector<uint8_t> rgba; uint32_t width = 0, height = 0; int left = 0, top = 0; };  // premultiplied; place in the picture
  struct Stats {
    uint64_t frames = 0;  // shown here
    uint64_t entered = 0, left = 0, late = 0;  // late: Flutter did not draw within kHandover
    // Why Flutter shows the stream after a failure, and where it failed (Step). Both go when a picture is shown here
    // again: after a lost card (until app 1.1.103 the first failure was for good, whatever it was).
    HRESULT failure = S_OK;
    int step = 0;
    double enterMs = 0, leaveMs = 0;  // the last ones
  };
  enum Step { kNone = 0, kDevice, kSwapChain, kTarget, kVisual, kCopy, kPresent, kHandle, kLost };
  // How long Flutter may take to draw the newest picture before this one is taken away all the same. (Whatever covers
  // the picture is drawn by the same frames, so nothing is held up by it.) Shorter when the stream has ended: Flutter
  // draws something else then.
  static constexpr std::chrono::milliseconds kHandover{200}, kEnded{50};
  // How often it is looked whether the card is still there while no picture comes or goes: one that was reset says so
  // only when it is asked, and what stood on the screen is gone with it.
  static constexpr unsigned long kLook = 1000;
  // A card that went away is tried again with the next picture that is uncovered, but not for ever: this way may be
  // what its driver cannot take.
  static constexpr int kLostMost = 3;

  DirectPicture() = default;
  ~DirectPicture() { Close(); }
  DirectPicture(const DirectPicture&) = delete;
  DirectPicture& operator=(const DirectPicture&) = delete;

  // Window thread. Pictures of width x height at `at` (client pixels of the top-level window `top`), from the next one on.
  // False: given up for good (Stats failure).
  bool Show(HWND top, POINT at, uint32_t width, uint32_t height, Source source, Image handle);
  // The toolbar looks different now.
  void Handle(Image handle);
  // Flutter shows the stream again, and when that is so (nothing of this lies over the window any more). An engine
  // is only stopped after that: while it stops, the window's thread draws nothing.
  void Leave();
  bool away() const { std::lock_guard<std::mutex> lock(mutex_); return !want_.on && !up_; }
  // The window goes away. Joins the thread.
  void Close();
  // Pictures go here now, not to Flutter. (Pictures of another size than Show was given are Flutter's, until one fits again.)
  bool showing() const { return showing_; }
  Stats stats() const { std::lock_guard<std::mutex> lock(mutex_); return stats_; }
  // Tests only: the next one fails at this step (kLost: the card says that it is gone).
  void FailForTests(int step) { fail_at_ = step; }
  void WarpForTests() { warp_ = true; }
  // Tests only: called on the presenting thread when it makes a device of its own (kDevice), when everything is ready and the picture is not taken yet (kPresent), and when it waits for the layer (kVisual).
  void AtForTests(std::function<void(int)> at) { at_ = std::move(at); }

 private:
  struct Want {
    bool on = false;
    uint64_t change = 0;
    HWND top = nullptr; POINT at{}; uint32_t width = 0, height = 0;
    std::shared_ptr<Source> source;
  };
  struct Stage;  // the presenting thread's own
  void Run() noexcept;
  void Wake();
  void Fail(Stage& stage, int step, HRESULT why);
  HRESULT Gone(ID3D11Device* device) const;
  bool Enter(Stage& stage, const Want& want);
  bool Picture(Stage& stage, const DecodedFrame& frame);
  bool DrawHandle(Stage& stage, const Image& handle);
  void HandOver(Stage& stage);

  mutable std::mutex mutex_;
  Want want_;
  std::shared_ptr<Image> handle_;
  uint64_t handle_change_ = 0;
  Stats stats_;
  bool stop_ = false, up_ = false;  // up_: the layer is, or is about to be, over the window
  bool over_ = false;  // given up for good
  int lost_ = 0;       // cards that went away while they showed the pictures
  std::function<void(int)> at_;
  void* wake_ = nullptr;  // HANDLE of an auto-reset event
  std::thread thread_;
  std::atomic<bool> showing_{false};
  std::atomic<int> fail_at_{0};
  std::atomic<bool> warp_{false};
};
}  // namespace multitap
