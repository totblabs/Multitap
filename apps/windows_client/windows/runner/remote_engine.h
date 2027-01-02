#ifndef MULTITAP_REMOTE_ENGINE_H_
#define MULTITAP_REMOTE_ENGINE_H_
#include <flutter/encodable_value.h>
#include <flutter/texture_registrar.h>
#include <atomic>
#include <condition_variable>
#include <chrono>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include "media_push.h"
#include "remote_audio.h"
#include "direct_picture.h"
#include "remote_decoder.h"
#include "gpu_video.h"
#include "part_clock.h"
#include "../../../../native/windows_video/lossless_tiles.hpp"
namespace multitap {
#ifdef MULTITAP_ENGINE_WAIT_HOOK
// Tests only (engine_quiesce_smoke): run by the decode worker when it found
// nothing to do, under the engine's lock, right before it waits.
extern void (*engine_wait_hook)();
#endif
class RemoteEngine {
 public:
  // How this engine decodes and presents. The defaults are the CPU path (the
  // Microsoft software decoder, RGBA pixel buffer); the Windows client asks for
  // hardware decoding and GPU presentation explicitly.
  struct Options {
    uint32_t fps = 60;
    uint32_t sourceWidth=0,sourceHeight=0;
    // The user's "하드웨어 디코딩" setting: DXVA / D3D11 decoding where an
    // adapter has an H.264 decoder, with the software decoder as the fallback.
    bool hardware_decode = false;
    // Convert on the GPU and hand Flutter a DXGI shared texture instead of a
    // pixel buffer. Needs a hardware render adapter (see gpu::Select).
    bool gpu_present = false;
    // The adapter Flutter renders this window on (AddRef'd copy; may be null).
    Microsoft::WRL::ComPtr<IDXGIAdapter> render_adapter;
    // Tests only: GPU presentation on WARP / the Basic Render Driver.
    bool allow_software_render = false, warp_render = false;
    // decoder-prestart-v1: see RemoteDecoder::Options::prestart.
    std::shared_ptr<DecoderPrestart> prestart;
    // The most a tile packet's new tiles wait for the picture they belong to
    // (the Host sends a tick's tiles right before its video), in ms. Shown with
    // that picture they cost no publication of their own; only tiles without
    // one appear alone. Negative: one picture time of `fps`. 0: at once unless
    // the video is queued already, as before (tests compare).
    int tile_hold_ms = -1;
    // sound-over-size-v1: the player of the engine before this one (QuiesceKeepingSound). Start
    // lets it go on with this stream's sound, or ends it where it cannot.
    std::shared_ptr<RemoteAudio> sound;
  };
  explicit RemoteEngine(flutter::TextureRegistrar* registrar, Options options = {}) : registrar_(registrar), options_(std::move(options)) {}
  ~RemoteEngine() { Stop(); }
  RemoteEngine(const RemoteEngine&) = delete;
  RemoteEngine& operator=(const RemoteEngine&) = delete;
  // `audio_opus`: audio packets are audio-opus-v1 (RemoteAudio::Start).
  int64_t Start(uint32_t width, uint32_t height, bool audio_enabled = true, bool audio_opus = false);
  void Stop();
  // A resize's held picture: decoding and audio stop, the texture stays
  // registered and keeps showing the newest frame until Stop.
  void Quiesce();
  // The same, but the sound plays on: its player, for the next engine (Options::sound). Whoever drops it ends it.
  std::shared_ptr<RemoteAudio> QuiesceKeepingSound();
  // Hidden windows (backlog #62): the window shows nothing of this stream
  // (minimized, cloaked, covered). Decoding and audio go on; Flutter is asked
  // for nothing and a CPU picture is converted at most every kHiddenPicture
  // (the thumbnail's). Shown again, the newest decoded picture is converted
  // and handed to Flutter at once. UI thread; kept across Start.
  void SetHidden(bool hidden);
  static constexpr std::chrono::milliseconds kHiddenPicture{1000};
  int64_t TextureId() const { return texture_id_; }
  // `watch` (input-latency-v1): report when the first decoded frame at or after
  // this video packet's PTS has been handed to the texture (Stats inputFrames).
  // A full decode queue is `full` (offer the packet again), never a failure.
  MediaPushResult Offer(const std::vector<uint8_t>& packet, bool watch = false);
  bool Push(const std::vector<uint8_t>& packet, bool watch = false) { return Offer(packet, watch) == MediaPushResult::accepted; }
  // Bounded decode queue: at most kQueuePackets packets / kQueueBytes bytes.
  static constexpr size_t kQueuePackets = 8, kQueueBytes = 12 * 1024 * 1024;
  flutter::EncodableMap Stats();
  // Bounded results: [pts, queued -> published microseconds], newest last.
  static constexpr size_t kWatchedFrames = 32, kWatchingPackets = 8;
  // decode-path-v1: packets whose pictures are not published yet (two wait for the GPU at most).
  static constexpr size_t kArrivingPackets = 64;
  // direct-present-v1: this stream for the window's DirectPicture (empty: not running).
  DirectPicture::Source Direct() const;
  // UI thread: a shared reference to the newest published frame and its
  // publication count. The CPU path copies no pixels and does not touch the
  // decoder; a GPU frame is read back once per publication (thumbnails).
  std::shared_ptr<const DecodedFrame> Latest(uint64_t* serial = nullptr) const;
  // Presentation (texture-pacing-v1). Flutter takes at most one frame per
  // display refresh. A frame published while an earlier one still waits for
  // Flutter is queued (not replaced), so two frames that arrive within one
  // refresh are both shown, on consecutive refreshes. Bounds keep latency:
  // at most PresentDepth frames wait, and a take shows the newest for one of
  // the reasons of TakeCut. The same rules apply to both texture kinds.
  // The depth is what the screen can catch up on within kCatchUpMs: frames come
  // in bursts after a radio pause, and a fast screen shows a burst of four in
  // the time a 60 Hz screen shows one (2 at 60 to 165 Hz, 3 at 180, 4 from 240).
  static constexpr size_t kPresentQueue = 2, kPresentQueueMost = 4;
  static constexpr double kCatchUpMs = 17.0;
  static size_t PresentDepth(int64_t refresh_hz) {
    if (refresh_hz <= 0) return kPresentQueue;
    return std::clamp<size_t>(size_t(kCatchUpMs * double(refresh_hz) / 1000.0), kPresentQueue, kPresentQueueMost);
  }
  // Tests only: the screen's refresh rate instead of the measured one (0 = measured).
  static inline std::atomic<int64_t> test_refresh_hz{0};
  // gpu-pipeline: GPU pictures that may be unfinished while the next packet is
  // decoded. One more waits for the oldest first, which is the decoder's load.
  static constexpr size_t kGpuInFlight = 2;
  // Tests only: every GPU picture is waited for before the next packet, as before gpu-pipeline.
  static inline std::atomic<bool> test_no_gpu_pipeline{false};
  static constexpr std::chrono::milliseconds kStaleFrame{100};
  // present-pace-v1: why a take skips the pictures that wait in front of the newest one.
  //   kBehind  a picture was left waiting by depth - 1 takes in a row, and the screen cannot show them all:
  //            either Flutter, asked for this take at once, came later than the next refresh (the PC does not
  //            draw as fast as pictures come), or pictures come faster than the screen refreshes (a 60 fps
  //            stream on a 50 Hz screen; measured over kArrivalWindow). A queue would only add delay: it
  //            stayed full for the whole session in a model of that screen, 11 ms more for every picture.
  //   kStood   takes came at the screen's pace, but no take has left the queue empty for kStandHold: pictures
  //            come exactly as fast as the screen shows them, so the waiting one's delay would stay for good.
  //   kStale   the oldest picture has waited kStaleFrame.
  // Otherwise the oldest is shown. A queue that stands while takes come on time is the stream's own unevenness
  // (two pictures within one refresh, none in the next): it empties at the next refresh without a picture.
  // Until then it costs the refreshes of the pictures that wait: one on screens up to 176 Hz (depth 2), up to
  // two up to 235 Hz and up to three above (12.5 ms at 240 Hz), for kStandHold at most. Cutting it at once, as
  // before, dropped a picture and repeated another each time: 2 to 5% of the pictures on 60 Hz screens whose
  // takes came at the screen's pace (2026-12-24).
  // An unknown refresh rate counts as late (the rule before present-pace-v1).
  enum class TakeCut { kNone, kBehind, kStood, kStale };
  static constexpr double kLateTake = 1.5;  // refresh intervals between two takes
  static constexpr std::chrono::milliseconds kStandHold{250};
  // Pictures come faster than the screen refreshes: their mean interval over kArrivalWindow is under this
  // share of the refresh interval. Four seconds hold 240 pictures at 60 a second, so a bunch that falls on
  // either side of the window's end moves the mean by about 1%; 60.00 pictures a second on a 59.94 Hz
  // screen are 0.1% apart and stay with kStood.
  static constexpr double kFasterStream = 0.985;
  static constexpr std::chrono::milliseconds kArrivalWindow{4000};
  // Tests only: another window (0 = kArrivalWindow).
  static inline std::atomic<int64_t> test_arrival_window_ms{0};
  // The mean time between two pictures that came for showing, over the last whole window (0 = not measured yet).
  // A window with a pause in it (a still screen) has a long mean, which is no faster stream.
  struct ArrivalPace {
    double ms = 0;
    std::chrono::steady_clock::time_point from{};
    uint32_t count = 0;
    void Came(std::chrono::steady_clock::time_point at, std::chrono::steady_clock::duration window = kArrivalWindow) {
      if (from == std::chrono::steady_clock::time_point{}) { from = at; count = 0; return; }
      ++count;
      if (at - from < window) return;
      ms = std::chrono::duration<double, std::milli>(at - from).count() / double(count);
      from = at; count = 0;
    }
  };
  static TakeCut ChooseTakeCut(size_t waiting, uint32_t backlog, size_t depth, double gap_ms, double refresh_ms, double stood_ms, double oldest_ms, double arrival_ms = 0) {
    if (waiting < 2) return TakeCut::kNone;
    const bool late = refresh_ms <= 0 || gap_ms > kLateTake * refresh_ms;
    const bool faster = arrival_ms > 0 && arrival_ms < kFasterStream * refresh_ms;
    if (backlog > 0 && backlog + 1 >= depth && (late || faster)) return TakeCut::kBehind;
    if (stood_ms >= double(kStandHold.count())) return TakeCut::kStood;
    if (oldest_ms > double(kStaleFrame.count())) return TakeCut::kStale;
    return TakeCut::kNone;
  }
  // show-rate-v1: a longer time between two takes is a pause of the presenter, not its drawing rate.
  static constexpr std::chrono::milliseconds kTakeHold{50};
  // 0 = CPU pixel buffer (glTexImage2D upload by Flutter's raster thread),
  // 1 = GPU surface (DXGI shared handle of a BGRA texture, no CPU copy).
  static constexpr int64_t kTexturePathPixelBuffer = 0, kTexturePathGpuSurface = 1;
  // Stall forensics: a gap of kStall or more between two decoded pictures (kind 1; a
  // lossless republish of the same picture does not count as one), or
  // between two frames Flutter took while the later one already waited (kind 2), leaves
  // a record of fixed numbers (Stats "stalls", newest last, at most kStallRecords each).
  static constexpr std::chrono::milliseconds kStall{250};
  static constexpr size_t kStallRecords = 8;
  struct Stall {
    uint64_t serial = 0; int kind = 1;
    std::chrono::steady_clock::time_point at;  // when it ended
    // pts_gap_ms (kind 1): how far apart the Host stamped the two frames around the gap
    // (an idle screen's 1 s refresh has about the whole gap; a late frame has little of it).
    double gap_ms = 0, decode_max_ms = 0, wait_ms = 0, pts_gap_ms = 0;
    uint32_t queue = 0, queue_max = 0, offers = 0, full = 0, decodes = 0, pending = 0, skipped = 0;
    bool key = false;
    // stall-part-v1 (kind 1): what the decoding thread spent the longest part of the gap in (part_clock.h),
    // how long that was, and the processor time the thread used during the gap.
    PartClock::Reading part;
  };
 private:
  struct Frames {
    std::mutex mutex;
    // Newest published frame: thumbnails, the lossless republish base, and
    // what Flutter redraws when it asks again with nothing new waiting.
    std::shared_ptr<DecodedFrame> latest;
    struct Pending {
      std::shared_ptr<DecodedFrame> frame;
      std::chrono::steady_clock::time_point published;
      // A lossless republish: it replaces the waiting frame it copied, and
      // the next published frame (which has all its tiles) replaces it.
      bool replaceable = false;
    };
    std::deque<Pending> pending;
    // Consecutive takes that left a frame waiting, and the first of them (none: the last take emptied the queue).
    uint32_t backlog = 0;
    std::chrono::steady_clock::time_point standing_since{};
    // How many frames may wait (PresentDepth of the screen) and the screen's refresh interval
    // (0 = unknown), both kept current by the worker.
    size_t depth = kPresentQueue;
    double refresh_ms = 0;
    // How fast pictures come for showing (a lossless republish is none; a hidden window measures nothing).
    ArrivalPace arrival;
    uint64_t published = 0, texture_frames = 0, skipped = 0, queued = 0, uploads = 0;
    // What `skipped` is made of (show-rate-v1). A picture that came and was never
    // handed to Flutter while the window was shown: the queue was full when the
    // next one came (lost_depth), a standing queue was cut (lost_backlog: TakeCut
    // kBehind or kStood; lost_stood are those of kStood among them), or it had
    // waited kStaleFrame (lost_stale). A lossless
    // republish is the same picture again and counts in none of them: of all
    // publications `republished` were such, and `replaced` waiting frames gave
    // way to one or were one. backlog_takes: takes that left a frame waiting.
    uint64_t republished = 0, replaced = 0, lost_depth = 0, lost_backlog = 0, lost_stood = 0, lost_stale = 0, backlog_takes = 0;
    // How often Flutter draws when it is asked without a pause: the time from a take that left a frame
    // waiting to the next take (the worker asked for that one at once), summed over such takes. A free
    // presenter answers in one refresh; one that cannot draw that often takes longer, and that time is
    // the most pictures a second the PC shows. A wait of kTakeHold or more is a pause, not a rate.
    uint64_t backlog_intervals = 0;
    double backlog_interval_ms = 0;
    // Published -> taken by Flutter; Flutter's callback -> buffer release
    // (the raster thread's texture upload). Lifetime totals since Start.
    double wait_total_ms = 0, upload_total_ms = 0;
    // CPU copy of `latest` when it is a GPU frame (Latest(), thumbnails).
    std::shared_ptr<DecodedFrame> cpu_copy;
    uint64_t cpu_copy_serial = 0;
    // direct-present-v1: set while the pictures go straight to Windows (the event to signal when one waits); how many
    // times Flutter took a picture, and whether it can still take any.
    void* direct_came = nullptr;
    uint64_t flutter_takes = 0;
    bool texture_gone = false;
    // Kind 2 stalls: the last take of a new frame, and the records.
    std::chrono::steady_clock::time_point last_take{};
    std::deque<Stall> present_stalls;
    uint64_t present_serial = 0;
  };
  // The worker's wait state, shared with the texture callback: Flutter may
  // still call it after Stop until its unregister completes, so the callback
  // only touches state it co-owns. A take that leaves a frame waiting asks
  // the worker to request one more Flutter frame (`remark`).
  struct Signal {
    std::mutex mutex;
    std::condition_variable wake;
    bool remark = false;
    // The window was shown again: the worker hands Flutter the newest picture.
    bool reveal = false;
    // gpu-pipeline: the GPU finished the oldest picture the worker holds back.
    bool completed = false;
  };
  struct QueuedPacket {
    std::vector<uint8_t> bytes;
    std::chrono::steady_clock::time_point enqueued;
    bool watch = false;
  };
  // RGBA vectors of frames whose last reference (engine or Flutter's held
  // pixel buffer) was dropped. The decoder reuses them for later frames; a
  // still-referenced frame is never written. Bounded to kSpareFrames, so at
  // most one more frame buffer is resident than with per-frame allocation.
  struct FrameBuffers {
    static constexpr size_t kSpareFrames = 1;
    std::mutex mutex;
    std::vector<std::vector<uint8_t>> spare;
  };
  // The GPU side of one stream's worker: converter, lossless overlay and the
  // decoder that feeds them (worker thread only).
  struct GpuWorker {
    gpu::Converter* converter = nullptr;
    gpu::Overlay* overlay = nullptr;
    RemoteDecoder* decoder = nullptr;
  };
  void Run(uint32_t width, uint32_t height);
  void EndDecoding();
  // Flutter's take, shared by both texture kinds: the next frame to show (see
  // kPresentQueue) or the newest again; null before the first frame.
  // Its first half: the next waiting frame by the queue's rules, null when none waits. `remark`: another one waits.
  static std::shared_ptr<DecodedFrame> TakeWaiting(Frames& frames, std::chrono::steady_clock::time_point taken, bool& remark);
  static std::shared_ptr<DecodedFrame> TakeForFlutter(const std::shared_ptr<Frames>& frames, const std::shared_ptr<Signal>& signal, std::chrono::steady_clock::time_point& taken);
  // Worker thread only: frame publication, and a tiles-v1 packet (decoded into
  // the compositor). Its tick's decoded frame composes every present tile; tiles
  // it did not come for (Options::tile_hold_ms) are republished over a copy of
  // the newest frame.
  void Publish(DecodedFrame&& frame, bool replaceable = false);
  // Hidden windows: a decoded picture kept unconverted, and the newest one shown again.
  void NoteDeferred(uint64_t pts);
  void ShowLatest();
  // A picture waits: whoever shows this stream now is told.
  void Announce();
  void AcceptLossless(lossless::Compositor& compositor, const std::vector<uint8_t>& packet, bool republish, GpuWorker& gpu);
  bool RepublishLossless(lossless::Compositor& compositor, GpuWorker& gpu);
  // GPU path: present tiles over a freshly converted frame (due drops first).
  HRESULT ComposeGpu(lossless::Compositor& compositor, GpuWorker& gpu, DecodedFrame& frame);
  DecodedFrame TakeFrame(uint32_t width, uint32_t height, uint64_t pts);
  void ReturnBuffer(std::vector<uint8_t>&& rgba);
  uint64_t lossless_packets_ = 0, lossless_republishes_ = 0;
  uint32_t lossless_present_ = 0;
  double lossless_compose_ms_ = 0, lossless_republish_ms_ = 0;
  bool lossless_poisoned_ = false, lossless_scaled_ = false;
  uint64_t lossless_restarts_ = 0;  // tiles-resync-v1: sources the Host started again
  uint64_t lossless_rebases_ = 0;   // tiles-keep-v1: packets taken that followed an older packet
  flutter::TextureRegistrar* registrar_;
  Options options_;
  // Chosen at Start (UI thread), before the worker runs.
  gpu::Selection selection_;
  std::unique_ptr<gpu::Converter> converter_;
  std::unique_ptr<gpu::Overlay> overlay_;
  bool present_gpu_ = false;
  std::shared_ptr<Frames> frames_;
  std::shared_ptr<FrameBuffers> buffers_;
  std::unique_ptr<flutter::TextureVariant> texture_;
  int64_t texture_id_ = -1;
  std::atomic<bool> running_{false}, hidden_{false};
  std::atomic<HRESULT> error_{S_OK};
  // Guarded by mutex_: decoded pictures kept unconverted while hidden.
  uint64_t deferred_ = 0;
  std::thread worker_;
  const std::shared_ptr<Signal> signal_ = std::make_shared<Signal>();
  std::mutex& mutex_ = signal_->mutex;
  std::condition_variable& wake_ = signal_->wake;
  std::deque<QueuedPacket> queue_;
  size_t queued_bytes_ = 0;
  uint64_t decode_calls_ = 0;
  uint64_t texture_notify_calls_ = 0, texture_remarks_ = 0;
  uint64_t lossless_deferred_ = 0;
  uint64_t rgba_buffer_reuses_ = 0;
  // Decoder MFT + colour conversion excludes the synchronous publish callback.
  // Notification includes shared-frame publication and Flutter's availability
  // call. These lifetime counters reset on Start; none measures presentation.
  double decode_total_ms_ = 0, decode_max_ms_ = 0;
  // decode_total_ms_ and what the lossless tiles over the pictures cost, with the
  // wait for the GPU that belongs to it: the worker's whole time on video packets.
  double decode_busy_ms_ = 0;
  double texture_notify_total_ms_ = 0, texture_notify_max_ms_ = 0;
  // Hardware decode / GPU conversion (guarded by mutex_, written by the worker).
  bool hardware_decode_ = false, decoder_prestarted_ = false;
  int decode_tier_ = 0;
  uint32_t decode_vendor_ = 0;
  uint64_t decoder_fallbacks_ = 0, gpu_dropped_ = 0;
  int64_t decoder_fallback_reason_ = 0;
  double gpu_convert_total_ms_ = 0, gpu_convert_max_ms_ = 0, gpu_wait_total_ms_ = 0;
  // decode-path-v1 (Stats publishDelayTotalMs / publishDelayFrames).
  double publish_delay_total_ms_ = 0; uint64_t publish_delay_frames_ = 0;
  // gpu-pipeline: pictures published after the worker had moved on to the next packet.
  uint64_t gpu_pipelined_ = 0;
  // Guarded by mutex_: watched packet PTS and its queued -> published time.
  std::deque<std::pair<uint64_t, int64_t>> watched_;
  // Guarded by mutex_: what happened since the last publication (kind 1 stalls), and the records.
  struct SincePublish { std::chrono::steady_clock::time_point at{}; uint32_t queue_max = 0, offers = 0, full = 0, decodes = 0; double decode_max_ms = 0; uint64_t skipped = 0, pts = 0; } since_;
  std::deque<Stall> stalls_;
  uint64_t stall_serial_ = 0;
  bool publishing_key_ = false;  // worker only: the packet being decoded is a key frame
  std::chrono::steady_clock::time_point depth_checked_{};  // worker only: when the screen's rate was last read
  PartClock parts_;  // worker only: where its time went since the last decoded picture
  bool audio_enabled_ = true;
  std::shared_ptr<RemoteAudio> audio_ = std::make_shared<RemoteAudio>();
};
}
#endif
