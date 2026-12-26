#pragma once
// direct-present-v1: a stream's pictures handed straight to Windows.
//
// Flutter draws the whole window again for every picture (into a target with
// four samples a pixel, resolved and copied to the window), so on weak graphics
// a large, fast screen costs more than decoding does. While nothing but the
// picture is to be seen, this window's pictures go into a DirectComposition
// swap chain that lies over the Flutter view instead: one copy each, and
// Flutter draws nothing at all. The pointer, the keyboard and dropped files
// still meet the Flutter view below. The folded handle of the session toolbar
// is the one thing over the picture that stays: Dart hands its image over
// (premultiplied, with its shadow) and it lies above the picture.
//
// Dart decides when the picture is uncovered (lib/ui/direct_picture.dart).
// Anything else - a menu, a notice, another size - is Flutter's: it is asked to
// draw the newest picture first, and only then this one is taken away, so the
// window never shows an old picture. Any failure does the same for good.
#include "remote_decoder.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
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
    // A picture was handed over: what the copy took.
    std::function<void(double ms)> shown;
    // Where pictures of the CPU path are uploaded (null: the default adapter).
    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
  };
  struct Image { std::vector<uint8_t> rgba; uint32_t width = 0, height = 0; int left = 0, top = 0; };  // premultiplied; place in the picture
  struct Stats {
    uint64_t entered = 0, left = 0, late = 0;  // late: Flutter did not draw within kHandover
    HRESULT failure = S_OK;
    int step = 0;  // where it failed (Step)
    double enterMs = 0, leaveMs = 0;  // the last ones
  };
  enum Step { kNone = 0, kDevice, kSwapChain, kTarget, kVisual, kCopy, kPresent, kHandle };
  // How long Flutter may take to draw the newest picture before this one is taken away all the same.
  static constexpr std::chrono::milliseconds kHandover{120};

  DirectPicture() = default;
  ~DirectPicture() { Close(); }
  DirectPicture(const DirectPicture&) = delete;
  DirectPicture& operator=(const DirectPicture&) = delete;

  // Window thread. Pictures of width x height at `at` (client pixels of the top-level window `top`), from the next one on.
  // False: given up for good (Stats failure).
  bool Show(HWND top, POINT at, uint32_t width, uint32_t height, Source source, Image handle);
  // The handle looks different now.
  void Handle(Image handle);
  // Flutter shows the stream again.
  void Leave();
  // The window goes away. Joins the thread.
  void Close();
  // Pictures go here now, not to Flutter. (Pictures of another size than Show was given are Flutter's, until one fits again.)
  bool showing() const { return showing_; }
  Stats stats() const { std::lock_guard<std::mutex> lock(mutex_); return stats_; }
  // Tests only: the next one fails at this step.
  void FailForTests(int step) { fail_at_ = step; }
  void WarpForTests() { warp_ = true; }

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
  bool Enter(Stage& stage, const Want& want);
  bool Picture(Stage& stage, const DecodedFrame& frame);
  bool DrawHandle(Stage& stage, const Image& handle);
  void HandOver(Stage& stage);

  mutable std::mutex mutex_;
  std::condition_variable unused_;
  Want want_;
  std::shared_ptr<Image> handle_;
  uint64_t handle_change_ = 0;
  Stats stats_;
  bool stop_ = false;
  void* wake_ = nullptr;  // HANDLE of an auto-reset event
  std::thread thread_;
  std::atomic<bool> showing_{false};
  std::atomic<int> fail_at_{0};
  std::atomic<bool> warp_{false};
};
}  // namespace multitap
