#pragma once
#include "support.hpp"
#include "audio_stats.hpp"
#include "opus_audio.hpp"
#include "capture_selection.hpp"
#include "stream_metrics.hpp"
#include "frame_encode_policy.hpp"
#include "broker_status.hpp"
#include "host_diagnostic_schedule.hpp"
#include "stream_prepare_diagnostics.hpp"
#include "encoder_diagnostics.hpp"
#include "track_input.hpp"
#include "session_stop.hpp"
#include "remote_pointer.hpp"
#include "lossless_tile_source.hpp"
#include "bitrate_session.hpp"
#include "track_bitrate.hpp"
#include "host_update.hpp"
#include "host_power.hpp"
#include "lock_stream.hpp"
#include "input_latency.hpp"
#include "direct_input.hpp"
#include "direct_input_validation.hpp"
#include "json_object.hpp"
#include "cursor_channel.hpp"
#include "background_video.hpp"
#include "text_input.hpp"
#include "touch_input.hpp"
#include "pen_input.hpp"
#include "edge_grab.hpp"
#include "caret_follow.hpp"
#include "frame_pacer.hpp"
#include "still_repaint.hpp"
#include "capture_loop_stats.hpp"
#include "audio_capture_control.hpp"
#include "stream_sound.hpp"
#include "speaker_mute_native.hpp"
#include "virtual_speaker_native.hpp"
#include "capture_topology_watch.hpp"
#include "capture_follow.hpp"
#include "capture_wgc_retry.hpp"
#include "encoder_early.hpp"
#include "stream_priority.hpp"
#include "stream_gpu_priority.hpp"
#include "gpu_capture.hpp"
#include "stream_encode_size.hpp"
#include "stream_size.hpp"
#include "tile_motion.hpp"
#include "path_frame_rate.hpp"
#include "arrival_frame_rate.hpp"
#include "send_queue.hpp"
#include "websocket_send.hpp"
#include "operational_log.hpp"
#include "held_record.hpp"
#include "boot_timeline.hpp"
#include "resource_sampler.hpp"
#include "stream_observability.hpp"
#include "host_observation_log.hpp"
#include "udp_probe_leg.hpp"
#include "broker_route.hpp"
#include "resize_stages.hpp"
#include "media_start_stages.hpp"
#include "thumbnail_capture.hpp"
#include "host_resume.hpp"
#include "broker_reconnect.hpp"
#include "media_warmup.hpp"
#include "capture_service_hold.hpp"
#include "secure_desktop_notice.hpp"
#include "secure_desktop_scope.hpp"
#include "secure_desktop_worker.hpp"
#include "input_reach.hpp"
#include "secure_desktop_tracks.hpp"
#include "system_input.hpp"
#include "system_input_tracks.hpp"
#include <condition_variable>
#include <deque>
#include <future>
#include <mutex>
#include <random>
#include <thread>

namespace host {
// path-edge-v1 (path_edge_record.hpp): the journal row of a stream whose rate stepped back from its path's edge.
inline void recordPathEdge(const PathEdgeGate::Row& row) noexcept {
  recordHostEvent("hostAction",{{"action",pathEdgeAction},{"ok",true},{"expected",row.kbps},{"stale",row.queueMs},{"items",row.more}});
}
// path-floor-v1 (path_edge_record.hpp): the path had become longer; its delay no longer counts as a queue.
inline void recordPathFloor(const PathEdgeGate::Row& row) noexcept {
  recordHostEvent("hostAction",{{"action",pathFloorAction},{"ok",true},{"expected",row.kbps},{"stale",row.queueMs},{"items",row.more},{"format",row.noiseMs}});
}
// office-rate-v1 (office_rate_record.hpp), the same.
inline void recordOfficeRate(const OfficeRateGate::Row& row) noexcept {
  recordHostEvent("hostAction",{{"action",officeRateAction},{"ok",true},{"expected",row.kbps},{"stale",row.fromKbps},{"format",row.paceKbps},{"items",row.proofs},{"cause",row.pacings},{"error",row.backlogs}});
}
// card-watch-v1 (card_watch.hpp): what the network card did while no report of the client came.
inline void recordCardGap(const CardGap& gap) noexcept {
  recordHostEvent("hostAction",{{"action",cardWatchAction},{"ok",true},{"expected",gap.milliseconds},{"items",gap.packetsIn},{"stale",gap.packetsOut},{"kib",gap.kibIn},{"format",gap.kibOut},{"missingOwned",gap.ownIn},{"missing",gap.ownOut},{"dropped",gap.lost},{"cause",gap.type}});
}
// The worker's records (hostAction 200 stage 200 + N, stream_prepare_diagnostics.hpp) each have their own stage:
// two meanings under one number read as each other, and one of them may be journalled ok and the other not.
// 41 a followed mode, 42 the GPU priority and 45 the way back to the GPU encoder are written as numbers below.
static_assert([] {
  constexpr uint32_t stages[]{streamStartCheckStage, workerLoopExceptionStage, 41, 42, gpucapture::gpuPathStage, secureDesktopNoticeStage, 45,
                              secure::inputRecordStage, audioCaptureRecordStage, cursor::cursorRecordStage, speakerMuteRecordStage,
                              captureTopologyRecordStage, wgcFailedStage, wgcRecoveredStage, tileMotionRecordStage, arrivalRateRecordStage, displayScaleSlowStage, slowCommandStage,
                              trackCaptureStartStage, trackCaptureRunStage, trackSettledStage, layoutKeepRecordStage, captureDeviceLostStage, displayCallStage, displayArrivedStage, personTokenStage, encodePaceRecordStage, lockstream::recordStage};
  for (size_t i = 0; i < std::size(stages); ++i) for (size_t j = i + 1; j < std::size(stages); ++j) if (stages[i] == stages[j]) return false;
  return true;
}(), "two worker records share a stage");
// Video, audio and cursor-v1 records (kind 3) carry the same media epoch.
inline void stampMediaEpoch(std::vector<uint8_t>& bytes,uint16_t epoch) {if(bytes.size()>=12&&(bytes[0]==1||bytes[0]==2||bytes[0]==cursor::mediaKind)){bytes[2]=uint8_t(epoch);bytes[3]=uint8_t(epoch>>8);}}
// Keep only an active streaming thread out of automatic display/system idle.
// This does not change a power plan, lock policy or the user's shutdown choice.
class StreamPowerActivity {
 public:
  using Setter = std::function<EXECUTION_STATE(EXECUTION_STATE)>;
  explicit StreamPowerActivity(Setter setter = [](EXECUTION_STATE state) { return SetThreadExecutionState(state); })
      : setter_(std::move(setter)), previous_(setter_(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED)) {}
  ~StreamPowerActivity() { if (previous_) setter_(previous_); }
  StreamPowerActivity(const StreamPowerActivity&) = delete;
  bool active() const { return previous_ != 0; }
 private:
  Setter setter_; EXECUTION_STATE previous_ = 0;
};
class AgentBridge {
 public:
  using Send = std::function<void(bool, std::vector<uint8_t>)>;
  virtual ~AgentBridge() = default;
  virtual void start(const Json&, Send) = 0;
  virtual void control(const Json&) = 0;
  virtual void stop() = 0;
  virtual SessionStopEvidence stopSession(const std::string&) {stop();return {};}
  virtual SessionStopEvidence stoppedSession(const std::string&) {return {};}
  virtual std::string capabilities() = 0;
  // This flag describes this exact report. It never crosses the wire.
  virtual std::string capabilitiesForSend(bool& idleLeasePending) {
    idleLeasePending = false;
    return capabilities();
  }
  virtual std::string signinEligibility() {return {};}
  // These are called only from actual authenticated main-WSS lifecycle sites.
  virtual void mainConnected(HINTERNET,std::function<bool(const std::string&)>,std::function<bool(HINTERNET)>) {}
  virtual void mainDisconnected(HINTERNET) {}
  virtual bool mainControl(HINTERNET,const Json&,uint64_t) {return false;}
  virtual void stopMainAdapters() {}
  virtual std::string diagnostics() {return "{}";}
  // The broker's answer to the last report; true while newer rows wait to be sent.
  virtual bool diagnosticsAcknowledged(bool) {return false;}
  virtual void displayControl(const Json&, Send) = 0;
  virtual void consoleControl(const Json&, Send) {}
  virtual void qemuConsoleControl(const Json&, Send) {}
  // ime-state-v1 (ime_state.hpp): one host.ime.query; the answer is sent later,
  // from another thread. Called on the receiving thread; never blocks.
  virtual void imeQuery(const Json&, Send) {}
  // Adaptive bitrate: a new target for the encoder of `session`. Called from
  // any Agent thread; an implementation may only store it (never block).
  virtual void bitrate(const std::string&, int) {}
  // The broker channel's send queue dropped video of the current stream: its
  // encoder must start a new IDR. Any Agent thread; only store it.
  virtual void keyFrame() {}
  // host-resume-v1: the broker channel came back. Cursor records the worker
  // sent meanwhile were dropped with the closed send queue, so the relay and
  // the client no longer hold what the worker's channel believes it sent: the
  // worker sends its shapes and state again (with the IDR asked for next).
  // Any Agent thread; only store it.
  virtual void cursorResend() {}
  // host-resume-v1: the stream is held through a lost broker channel, and it
  // continues. The session's clipboard channel is lost with the broker channel:
  // its failed dials cost no attempt while held, and the resumed stream starts
  // it again (clipboard_reconnect.hpp). Any Agent thread; neither blocks.
  virtual void clipboardAway() {}
  virtual void clipboardResumed() {}
  // held-end-v1: what the stream of this session said when it ended by itself (its stream.unavailable), nothing
  // while it runs. With the broker channel away, or going, that word is dropped with the closed send queue; the Agent
  // says it again to the Broker that takes the kept session back. Any Agent thread; never blocks.
  virtual std::optional<std::string> ownEnd(const std::string&) { return std::nullopt; }
  // channel-resume-v1 (channel_redial.hpp): the Broker says the session's client left (its socket is being
  // replaced) or is back. The side channels wait for it as they wait for this Host's own channel, and start
  // again when both are there. Any Agent thread; neither blocks.
  virtual void peerAway() {}
  virtual void peerBack() {}
  // thumbnail-capture-v1 (thumbnail_capture.hpp): one launcher picture on the
  // broker's request. Blocking; the Agent calls it on its own thumbnail thread.
  virtual ThumbnailShot thumbnail() { return {}; }
  // udp-media-v1 LOSS: frames after `lastGoodPts` never reached the client's decoder. The
  // next frame references only that frame or older, or is an IDR. Any Agent thread; only store it.
  virtual void recover(uint64_t) { keyFrame(); }
  // tiles-keep-v1, right before `recover` for the same LOSS: the client took no tile packet from this
  // sequence on (lossless_tile_source.hpp, lost). Any Agent thread; only store it.
  virtual void tilesLost(uint32_t) {}
  // tiles-hold-v1: the stream's media is about to go on UDP; no tiles are added for a moment (lossless_tile_source.hpp,
  // hold). Any Agent thread; only store it.
  virtual void holdTiles() {}
};
// hostAction 241 stage: why the Host closed an established broker channel
// (labels: server/admin/js/labels.js hostChannelCloseCodes). Index 0 unused.
inline constexpr const char* hostChannelCloseCodes[] = {"", "transport_closed", "send_failed", "heartbeat_timeout", "protocol_rejected", "send_queue_stalled", "service_stopping"};
inline uint32_t hostChannelCloseCode(const char* reason) {
  for (uint32_t index = 1; index < std::size(hostChannelCloseCodes); ++index) if (std::string_view(reason) == hostChannelCloseCodes[index]) return index;
  return 0;
}
// Keep only the numeric peer status; a close reason may contain private text.
// host-machine-v1: the named reason of a refused channel upgrade (relay.mjs
// reject: X-Multitap-Host-Error), or empty. Only lowercase codes are read.
inline std::string hostChannelRefusal(HINTERNET request) {
  wchar_t value[64]{}; DWORD size = sizeof(value) - sizeof(wchar_t);
  if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_CUSTOM, L"X-Multitap-Host-Error", value, &size, WINHTTP_NO_HEADER_INDEX)) return {};
  std::string code; for (const wchar_t* at = value; *at; at++) { if (!((*at >= L'a' && *at <= L'z') || *at == L'_') || code.size() >= 48) return {}; code += char(*at); }
  return code;
}
template<class Query> inline uint32_t hostChannelRemoteCloseCode(Query&& query) {
  USHORT code=0;DWORD used=0;std::array<char,128> ignored{};
  const auto result=query(&code,ignored.data(),DWORD(ignored.size()),&used);
  SecureZeroMemory(ignored.data(),ignored.size());
  return result==NO_ERROR&&code>=1000&&code<=4999?uint32_t(code):0;
}
// host-closing-v1: a broker whose capabilities ACK names this protocol accepts
// one {"type":"host.closing","reason"} before a deliberate close; its sessions
// then end with that reason as their detail instead of a bare disconnect.
inline constexpr char hostClosingProtocol[] = "host-closing-v1";
// keyframe-v1 (capability keyFrameProtocol): the Host codes its next frame as
// an IDR on {"type":"stream.keyframe","sessionId"}, so a relay may skip video
// for a client that falls behind and resume it at that IDR.
inline constexpr char keyFrameProtocol[] = "keyframe-v1";
class RemoteInput {
 public:
  using Injector = std::function<UINT(INPUT&)>;
  struct EnterBatchResult { UINT accepted=0; bool scopeCurrent=false; };
  using SigninEnterBatch = std::function<EnterBatchResult(std::array<INPUT,2>&)>;
  // touch-input-v1 contacts use their own backend (touch_input.hpp); an empty
  // one refuses every touch frame, so a substituted injector never reaches
  // real touch injection by default. The same holds for the pen of
  // pen-input-v1 (pen_input.hpp).
  explicit RemoteInput(Injector injector = [](INPUT& input) { return SendInput(1, &input, sizeof(input)); }, bool automaticReleaseRetry = false,RemotePointerBounds bounds=remotePointerDesktopBounds,TouchInjectionBackend touch={},SigninEnterBatch signinEnter={},PenInjectionBackend pen={}) : inject_(std::move(injector)),signinEnter_(std::move(signinEnter)),bounds_(std::move(bounds)),touch_(std::move(touch),bounds_,automaticReleaseRetry),pen_(std::move(pen),bounds_,automaticReleaseRetry) {
    if (automaticReleaseRetry) releaseWorker_ = std::thread([this] { retryReleases(); });
  }
  explicit RemoteInput(bool automaticReleaseRetry) : RemoteInput([](INPUT& input) { return SendInput(1, &input, sizeof(input)); }, automaticReleaseRetry, remotePointerDesktopBounds, nativeTouchInjection(), {}, nativePenInjection()) { numLock_ = [] { return (GetKeyState(VK_NUMLOCK) & 1) != 0; }; penButton_ = penButtonWay; injectAll_ = [](std::vector<INPUT>& inputs) { return SendInput(UINT(inputs.size()), inputs.data(), sizeof(INPUT)); }; }
  // How this desktop's NumLock is read. Without it the keypad is injected as it comes.
  void numLock(std::function<bool()> reader) { std::lock_guard lock(mutex_); numLock_ = std::move(reader); }
  // Where a pen's drag with the side button goes in as the left mouse button, and from how far on (pen_input.hpp). Without it a pen is always a pen.
  void penButton(std::function<PenButtonWay(POINT)> way) { std::lock_guard lock(mutex_); penButton_ = std::move(way); }
  ~RemoteInput() {
    { std::lock_guard lock(mutex_); releaseClosing_ = true; }
    releaseWake_.notify_one();
    if (releaseWorker_.joinable()) releaseWorker_.join();
  }
  // Releases keys and buttons, cancels every held touch contact and takes the pen away.
  void reset() {
    { std::lock_guard lock(mutex_); stroke_.reset(); endLookLocked(); endEdgeLocked(); resetLocked(); }
    touch_.release();
    pen_.release();
  }
  void retry() { std::lock_guard lock(mutex_); if (releasePending_) resetLocked(); }
  size_t pending() { std::lock_guard lock(mutex_); return keys_.size() + buttons_.size() + size_t(textUnit_.has_value()); }
  // A pointer button this injector pressed is still down (a drag in progress).
  bool buttonHeld() { std::lock_guard lock(mutex_); return !buttons_.empty(); }
  void area(RECT value) { area(value, value); }
  // picture: where the whole picture would be, when it shows that area with bars beside it (lock_stream.hpp around).
  void area(RECT value, RECT picture) {
    std::lock_guard lock(mutex_);
    if (!EqualRect(&area_, &value)) { endLookLocked(); endEdgeLocked(); }  // both are places of the former one
    area_ = value; picture_ = picture;
  }
  // The desktop pixel of the last position the client named, whether or not Windows took the input there
  // (it drops a movement over a window above this process, and the pointer stays where it was).
  std::optional<POINT> aimed() { std::lock_guard lock(mutex_); return aimed_; }
  // The desktop pixel of a place on the streamed picture; nothing while no picture is streamed.
  std::optional<POINT> place(double x, double y) {
    std::lock_guard lock(mutex_);
    if (!(x >= 0 && x <= 1) || !(y >= 0 && y <= 1) || picture_.right - picture_.left < 2 || picture_.bottom - picture_.top < 2) return std::nullopt;
    return POINT{LONG(std::lround(picture_.left + x * double(picture_.right - picture_.left - 1))), LONG(std::lround(picture_.top + y * double(picture_.bottom - picture_.top - 1)))};
  }
  // file-drop-v1: this Host holds the pointer for a moment to put files down (file_drop.hpp). The client's movements are passed over
  // meanwhile (the next one says where the pointer is); a button or the wheel waits, so nothing the user presses is lost.
  // It never lasts longer than holdLongest, whatever became of the one who asked.
  void holdPointer(bool held) {
    { std::lock_guard lock(holdMutex_); holdUntil_ = held ? std::chrono::steady_clock::now() + holdLongest : std::chrono::steady_clock::time_point{}; }
    holdEnded_.notify_all();
  }
  // Another process injected this input (system_input.hpp). What it lets go of may have been pressed here, before
  // that process took over, or a moment after: it is let go of here too (a second release does nothing). A finger
  // that was put down here cannot go on there, so it ends, and so does a pen. And the mouse is where that process has put it:
  // a look for a line (edge-grab-v1) is over, and does not bring it back.
  void injectedElsewhere(const Json& message) {
    const auto kind = message.get("event").string();
    if (kind == "move" || kind == "moveRelative" || kind == "button" || kind == "wheel") { std::lock_guard lock(mutex_); mouseWas_.reset(); endLookLocked(); }
    if (kind == "touch") { { std::lock_guard lock(mutex_); endLookLocked(); endEdgeLocked(); } touch_.release(); return; }
    // Over a window this process may not reach Windows drops the release without a word: it goes where the drag began.
    if (kind == "pen") { (void)endStroke(true); pen_.release(); return; }
    const auto* down = std::get_if<bool>(&message.get("down").value);
    if (!down || *down) return;
    std::lock_guard lock(mutex_);
    if (kind == "key") {
      const double vk = message.get("vk").number(-1), scan = message.get("scan").number(0);
      // A Shift that Windows lifted around a keypad key on the client (0x200, see apply) is still held.
      if (!(vk >= 1 && vk <= 255) || ((vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT) && scan >= 0 && scan <= 65535 && (WORD(scan) & 0x200))) return;
      const auto held = keys_.find(WORD(vk));
      if (held == keys_.end()) return;
      INPUT input = keyInput(held->first, held->second, true);
      if (inject_(input) == 1) keys_.erase(held); else releaseFailed();
    } else if (kind == "button") {
      const auto held = buttons_.find(message.get("button").string());
      if (held == buttons_.end()) return;
      INPUT input{}; input.type = INPUT_MOUSE; remotePointerButtonInput(input.mi, *held, false);
      if (inject_(input) == 1) buttons_.erase(held); else releaseFailed();
    }
  }
  bool apply(const Json& message) {
    const auto kind = message.get("event").string();
    if (heldPointer(kind)) return true;
    std::lock_guard lock(mutex_);
    if (releasePending_) resetLocked();
    if (releasePending_) return false;
    INPUT input{};
    if (kind == "key") {
      const double virtualKey = message.get("vk").number(-1), scanCode = message.get("scan").number(0);
      if (virtualKey < 1 || virtualKey > 255 || std::floor(virtualKey) != virtualKey || scanCode < 0 || scanCode > 65535 || std::floor(scanCode) != scanCode) return false;
      const WORD vk = WORD(virtualKey); const bool down = message.get("down").boolean();
      // Hangul/Hanja are semantic IME actions. A client keyboard may report
      // E0 F1/F2 or Right Alt here; SCANCODE would ignore this virtual key and
      // reinterpret the physical key using the host keyboard's layout.
      const bool imeAction = vk == VK_HANGUL || vk == VK_HANJA;
      Key key{imeAction ? WORD(0) : WORD(scanCode), !imeAction && message.get("extended").boolean()};
      // A client's hook reports the layout's extended mark, which is not an E0 prefix for
      // three keys (measured with SendInput): E0 45 and E0 36 name no key, the plain codes are
      // NumLock and Right Shift; and a Pause key reports the plain 0x45 that is NumLock, so it
      // goes by its virtual key.
      if (key.scan) {
        if (vk == VK_NUMLOCK || vk == VK_RSHIFT) key.extended = false;
        else if (vk == VK_PAUSE && key.scan == 0x45) key = Key{0, false};
      }
      // With NumLock on, Windows lifts a held Shift around a keypad key, and a client's hook
      // reports that as a Shift release with 0x200 in the scan code (measured: 0x22A). It is no
      // key press of the user's: this desktop lifts its own Shift the same way when it gets the
      // keypad's scan code. It does tell that the client's NumLock is on.
      const bool shift = vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT;
      if (shift && (key.scan & 0x200)) { shiftLifted_ = !down; return true; }
      if (shift) shiftLifted_ = false;
      // A key sent without a scan code (Android's hardware keyboard sends letters
      // with 0): keep the virtual key that was sent and add this layout's scan code,
      // which Windows then reports with it. A scan code of 0 may keep the Korean IME
      // from composing. E1 keys (Pause) have no single scan code and stay as they were.
      // The navigation keys get the keypad's code without E0 (Left: 0x4B on the Korean
      // layout, measured); on a keyboard they are the extended ones.
      if (!imeAction && !key.scan) if (const UINT mapped = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX); (mapped & 0xff) && ((mapped >> 8) == 0 || (mapped >> 8) == 0xe0))
        key = Key{WORD(mapped & 0xff), key.extended || (mapped >> 8) == 0xe0 || vk == VK_INSERT || vk == VK_DELETE || (vk >= VK_PRIOR && vk <= VK_DOWN), true};
      // Release exactly the input we successfully pressed, even if the sender's
      // key-up carries no scan or a different layout has become active.
      if (const auto held = keys_.find(vk); held != keys_.end()) key = held->second;
      // Secure attention is not simulated by ordinary SendInput.
      if (vk == VK_DELETE && down && (keys_.contains(VK_CONTROL) || keys_.contains(VK_LCONTROL) || keys_.contains(VK_RCONTROL)) && (keys_.contains(VK_MENU) || keys_.contains(VK_LMENU) || keys_.contains(VK_RMENU))) return false;
      // Opt-in exists only in the authenticated Winlogon pipeline. Normal
      // desktop input retains its exact hold/repeat behavior and injector.
      if(signinEnter_&&vk==VK_RETURN&&enterTapAwaitingUp_){if(!down)enterTapAwaitingUp_=false;return true;}
      if(signinEnter_&&vk==VK_RETURN&&down&&key.scan==0x1c&&keys_.empty()&&buttons_.empty()&&!textUnit_){
        std::array<INPUT,2> batch{keyInput(vk,key,false),keyInput(vk,key,true)};
        const auto result=signinEnter_(batch);
        if(result.accepted==2){enterTapAwaitingUp_=true;return result.scopeCurrent;}
        if(result.accepted){keys_[vk]=key;releaseFailed();}
        return false;
      }
      // A keypad key comes with its scan code and with what it meant on the client's keyboard
      // (0x4B as VK_NUMPAD4 or as VK_LEFT), so the virtual key tells the client's NumLock. The
      // injected scan code means what this desktop's NumLock says. Put this NumLock where the
      // client's is first, and the keypad follows the keyboard the user is looking at.
      // A navigation key under a held Shift tells nothing: NumLock on gives the same.
      if (down && numLock_ && keypad(key) && !keys_.contains(vk) && !keys_.contains(VK_NUMLOCK)) {
        const bool digit = (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) || vk == VK_DECIMAL;
        const bool navigation = vk == VK_CLEAR || vk == VK_INSERT || vk == VK_DELETE || (vk >= VK_PRIOR && vk <= VK_DOWN);
        const bool shiftHeld = keys_.contains(VK_SHIFT) || keys_.contains(VK_LSHIFT) || keys_.contains(VK_RSHIFT);
        std::optional<bool> client;
        if (digit || shiftLifted_) client = true; else if (navigation && !shiftHeld) client = false;
        if (client && numLock_() != *client) tapNumLock();
      }
      input = keyInput(vk, key, !down);
      if (inject_(input) == 1) { if (down) keys_[vk] = key; else keys_.erase(vk);return true; } else if (!down && keys_.contains(vk)) releaseFailed();
      return false;
    }
    if (kind == "move" || kind == "moveRelative" || kind == "button" || kind == "wheel") {
      endLookLocked();
      auto planned=planRemotePointerInput(message,area_,bounds_);
      if(!planned){
        // A topology change must not strand a button we already pressed.
        // Only releases may retry, without reusing the rejected coordinates.
        const auto button=message.get("button").string();
        if(kind=="button"&&remotePointerButton(button)&&std::holds_alternative<bool>(message.get("down").value)&&!message.get("down").boolean()&&buttons_.contains(button))releaseFailed();
        return false;
      }
      if(planned->input.mi.dwFlags&MOUSEEVENTF_ABSOLUTE)aimed_=POINT{LONG(std::lround(area_.left+message.get("x").number(0)*double(area_.right-area_.left-1))),LONG(std::lround(area_.top+message.get("y").number(0)*double(area_.bottom-area_.top-1)))};
      if(inject_(planned->input)==1){if(kind=="button"){if(planned->down)buttons_.insert(planned->button);else buttons_.erase(planned->button);}return true;}
      if(kind=="button"&&!planned->down&&buttons_.contains(planned->button))releaseFailed();
    }
    return false;
  }
  // text-input-v1: one committed text as Unicode key events, all or nothing
  // validated first. A failed Unicode key-up follows the same release retry.
  bool text(const Json& message) {
    const auto units = textInputUnits(message);
    if (!units) return false;
    std::lock_guard lock(mutex_);
    if (releasePending_) resetLocked();
    if (releasePending_) return false;
    for (auto input : textInputEvents(*units)) {
      const bool up = (input.ki.dwFlags & KEYEVENTF_KEYUP) != 0;
      if (inject_(input) != 1) { if (up) releaseFailed(); return false; }
      if (up) textUnit_.reset(); else textUnit_ = input.ki.wScan;
    }
    return true;
  }
  // touch-input-v1: one touch frame on the streamed source rectangle,
  // validated as a whole first (touch_input.hpp).
  bool touch(const Json& message) {
    auto frame = touchInputFrame(message);
    if (!frame) return false;
    RECT target{};
    {
      std::lock_guard lock(mutex_);
      if (releasePending_) resetLocked();
      if (releasePending_) return false;
      target = area_;
      if (const auto at = touchInputPoint(frame->front().x, frame->front().y, area_)) aimed_ = *at;
      if (!touch_.held()) fingerCame_ = GetTickCount();
      if (!edgeFingerLocked(*frame)) return true;
    }
    return touch_.apply(*frame, target, std::chrono::steady_clock::now());
  }
  // edge-grab-v1 (edge_grab.hpp). A question about the one finger that is down, which rests there from now on for the look this
  // returns: until it moves away, is lifted or anything else is done with the mouse. Nothing: no look.
  std::optional<edge::Asked> edgeAsked(const Json& message) {
    const auto asked = edge::question(message);
    if (!asked) return {};
    std::lock_guard lock(mutex_);
    endLookLocked();
    const auto finger = touchInputPoint(asked->x, asked->y, area_);
    if (!finger || releasePending_ || edgeDrag_ || stroke_ || !buttons_.empty() || !touch_.only(asked->id)) return {};
    // Never farther than a finger is wide, whatever is asked for.
    const auto reach = [](double share, LONG from, LONG to) { return int(std::clamp<double>(std::lround(share * double(int64_t(to) - from - 1)), 1, 160)); };
    edge::Asked look{++edgeToken_, asked->id, *finger, reach(asked->w, area_.left, area_.right), reach(asked->h, area_.top, area_.bottom), area_, {}};
    resting_ = Resting{look.token, look.id, *finger, std::max(2, std::min(look.reachX, look.reachY) / 2)};
    return look;
  }
  // The look's own thread: whether the finger still rests, the mouse for a moment beside it, and what was found.
  bool edgeResting(uint64_t token) { std::lock_guard lock(mutex_); return resting_ && resting_->token == token; }
  bool edgeHover(uint64_t token, const std::vector<POINT>& moves, bool chromium) {
    std::lock_guard lock(mutex_);
    if (!resting_ || resting_->token != token) return false;
    if (!mouseWas_) { POINT was{}; mouseWas_ = GetCursorPos(&was) ? was : resting_->at; }
    lookTime_ = chromium ? edge::earlier(fingerCame_) : 0;
    return injectMoves(moves, lookTime_);
  }
  void edgeBack(uint64_t token) { std::lock_guard lock(mutex_); if (resting_ && resting_->token == token) mouseBackLocked(); }  // else who ended it brought the mouse back
  bool edgeFound(uint64_t token, const edge::Line& line) { std::lock_guard lock(mutex_); if (!resting_ || resting_->token != token) return false; edgeLine_ = line; return true; }
  // The finger moves across the line this Host named: its touch is taken back, and the left button goes down on the line.
  bool edgeTake(const Json& message) {
    const auto id = edge::taken(message);
    if (!id) return false;
    std::lock_guard lock(mutex_);
    if (releasePending_ || edgeDrag_ || !buttons_.empty() || !edgeLine_ || !resting_ || resting_->id != *id) return false;
    edge::Drag drag{*id, *edgeLine_, resting_->at, edgeLine_->press, {}};
    endLookLocked();
    if (drag.line.aside && !touchAsideLocked(drag)) return false;
    TouchContactInput gone; gone.id = *id; gone.phase = TouchPhase::cancel;
    const auto now = std::chrono::steady_clock::now();
    if (!touch_.apply({gone}, area_, now)) return false;
    drag.listens = now + penMouseRest;
    if (drag.line.chromium || drag.line.aside) drag.early = edge::earlier(fingerCame_);
    if (drag.line.wait) edge::native::rest(drag.line.wait);
    std::vector<INPUT> press{edge::mouseTo(drag.mouse, bounds_(), drag.early), edge::leftButton(true, drag.early)};
    const UINT done = injectAll(press);
    if (done >= 2) { buttons_.insert("left"); edgeDrag_ = drag; }
    return done >= 2;
  }
  bool edgeHeld() { std::lock_guard lock(mutex_); return edgeDrag_.has_value(); }
  size_t touchHeld() { return touch_.held(); }
  RemoteTouch::Stats touchStats() { return touch_.stats(); }
  // pen-input-v1: one pen frame on the streamed source rectangle, validated
  // as a whole first (pen_input.hpp).
  bool pen(const Json& message) {
    const auto frame = penInputFrame(message);
    if (!frame) return false;
    RECT target{};
    {
      std::lock_guard lock(mutex_);
      if (releasePending_) resetLocked();
      if (releasePending_) return false;
      target = area_;
      if (const auto at = touchInputPoint(frame->x, frame->y, area_)) aimed_ = *at;
    }
    if (const auto taken = buttonStroke(*frame, target)) return *taken;
    return pen_.apply(*frame, target, std::chrono::steady_clock::now());
  }
  // A stroke with the side button that waits to be a drag or a tap, or is a drag: reset() ends it.
  bool strokeHeld() { std::lock_guard lock(mutex_); return stroke_.has_value(); }
  // Where the pen is for Windows; and its keep-alive, for an owner that runs no thread for it (system_input_entry.hpp).
  RemotePen::Place penPlace() { return pen_.place(); }
  void penTick() { pen_.tick(std::chrono::steady_clock::now()); }
  RemotePen::Stats penStats() { return pen_.stats(); }
 private:
  // edge-grab-v1: a finger the client asked about, how far it may go before it no longer rests, and the line it was told of.
  struct Resting { uint64_t token = 0; uint32_t id = 0; POINT at{}; int still = 0; };
  std::optional<Resting> resting_; std::optional<POINT> mouseWas_; std::optional<edge::Line> edgeLine_; std::optional<edge::Drag> edgeDrag_; uint64_t edgeToken_ = 0;
  DWORD fingerCame_ = 0, lookTime_ = 0;  // when the first of the fingers that are down came; the time the look's movements carry
  std::function<UINT(std::vector<INPUT>&)> injectAll_;  // several in one call; without it one after the other
  UINT injectAll(std::vector<INPUT>& inputs) {
    if (injectAll_) return injectAll_(inputs);
    UINT done = 0; for (auto& input : inputs) { if (inject_(input) != 1) break; ++done; }
    return done;
  }
  bool injectMoves(const std::vector<POINT>& moves, DWORD time) {
    const RECT desktop = bounds_(); std::vector<INPUT> inputs;
    for (const POINT& at : moves) inputs.push_back(edge::mouseTo(at, desktop, time));
    return injectAll(inputs) == inputs.size();
  }
  void mouseBackLocked() { if (const auto was = std::exchange(mouseWas_, std::nullopt)) (void)injectMoves({*was}, lookTime_); }
  // The finger no longer rests: the mouse is back before whatever ended it is done.
  void endLookLocked() { resting_.reset(); edgeLine_.reset(); mouseBackLocked(); }
  // Over a browser the touch that is about to be taken back first goes where it is neither a tap nor a swipe (edge::aside). The
  // button waits for it: a page that sees the finger lifted after the button went down could take it for the end of the drag.
  bool touchAsideLocked(const edge::Drag& drag) {
    const auto at = edge::aside(drag.line, drag.rest, area_);
    const auto go = [&](POINT to) {
      TouchContactInput contact; contact.id = drag.id; contact.phase = TouchPhase::move;
      contact.x = double(to.x - area_.left) / double(int64_t(area_.right) - area_.left - 1); contact.y = double(to.y - area_.top) / double(int64_t(area_.bottom) - area_.top - 1);
      return touch_.apply({contact}, area_, std::chrono::steady_clock::now());
    };
    if (!go(at[0])) return false;
    edge::native::rest(edge::touchStill);
    return go(at[1]);
  }
  // The drag is over: the button goes up there, or where the line is now.
  void endEdgeLocked(std::optional<POINT> there = {}) {
    const auto drag = std::exchange(edgeDrag_, std::nullopt);
    if (!drag) return;
    const POINT at = there.value_or(drag->mouse);
    const DWORD time = drag->time(); std::vector<INPUT> release;
    if (at.x != drag->mouse.x || at.y != drag->mouse.y) release.push_back(edge::mouseTo(at, bounds_(), time));
    release.push_back(edge::leftButton(false, time));
    if (injectAll(release) == release.size()) buttons_.erase("left"); else releaseFailed();
  }
  // A touch frame: the finger that holds a line moves it, and its part of the frame ends here. False: nothing else was in it.
  bool edgeFingerLocked(std::vector<TouchContactInput>& frame) {
    if (resting_) for (const auto& contact : frame) {
      const auto at = touchInputPoint(contact.x, contact.y, area_);
      if (contact.id == resting_->id && contact.phase == TouchPhase::move && at && std::abs(at->x - resting_->at.x) <= resting_->still && std::abs(at->y - resting_->at.y) <= resting_->still) continue;
      endLookLocked(); break;
    }
    if (!edgeDrag_) return true;
    const auto mine = std::find_if(frame.begin(), frame.end(), [this](const TouchContactInput& contact) { return contact.id == edgeDrag_->id; });
    if (mine == frame.end()) return true;
    const auto contact = *mine; frame.erase(mine);
    if (contact.phase == TouchPhase::cancel) endEdgeLocked(edgeDrag_->line.press);
    else if (const auto at = touchInputPoint(contact.x, contact.y, area_)) {
      const POINT to = edge::dragged(edgeDrag_->line, edgeDrag_->rest, *at, area_);
      if (contact.phase == TouchPhase::up) endEdgeLocked(to);
      else if (to.x != edgeDrag_->mouse.x || to.y != edgeDrag_->mouse.y) {
        edgeDrag_->mouse = to;
        (void)injectMoves({to}, edgeDrag_->time());
      }
    }
    return !frame.empty();
  }
  // pen-button-drag-v1 (pen_input.hpp): a stroke that began with the side button. It
  // waits until it is a drag, which then is the left mouse button's from where the pen came down, or is lifted again, which is the pen's
  // tap with the button: a right click. Over Chromium a pen that touches nothing is the mouse, too: it passes over what the mouse does for
  // half a second after a pen's last word (penMouseRest). Only the thread that brings the pen's frames moves a stroke on; anyone may end it.
  // place, moved: where the mouse last went in the drag, and when.
  struct ButtonStroke { PenInput down; POINT at{}; PenInput last; PenButtonWay way; bool dragging = false; POINT place{}; std::chrono::steady_clock::time_point moved{}; };
  bool penMouse(const char* event, const PenInput& at, std::optional<bool> down = {}) {
    Json::Object message; message["type"].value = std::string("input"); message["event"].value = std::string(event); message["x"].value = at.x; message["y"].value = at.y;
    if (down) { message["button"].value = std::string("left"); message["down"].value = *down; }
    Json value; value.value = std::move(message); return apply(value);
  }
  // The stroke is over: the button it holds goes up, where the pen was last or where the drag began.
  bool endStroke(bool whereItBegan = false) {
    std::optional<ButtonStroke> stroke;
    { std::lock_guard lock(mutex_); stroke.swap(stroke_); }
    return !stroke || !stroke->dragging || penMouse("button", whereItBegan ? stroke->down : stroke->last, false);
  }
  // Nothing: an ordinary frame of the pen.
  std::optional<bool> buttonStroke(const PenInput& pen, const RECT& area) {
    const auto as = [&](PenInput frame, PenPhase phase) { frame.phase = phase; return pen_.apply(frame, area, std::chrono::steady_clock::now()); };
    const auto at = touchInputPoint(pen.x, pen.y, area);
    std::optional<ButtonStroke> stroke; std::function<PenButtonWay(POINT)> from;
    { std::lock_guard lock(mutex_); stroke = stroke_; from = penButton_; }
    if (pen.phase != PenPhase::move && pen.phase != PenPhase::up) {
      // Taken away from the hand (a palm, a gesture of the phone): what was dragged must not be dropped where the pen happened to be.
      if (stroke) (void)endStroke(pen.phase == PenPhase::cancel);
      const bool asks = !pen.eraser && (pen.phase == PenPhase::hover || (pen.phase == PenPhase::down && pen.barrel));
      const PenButtonWay way = asks && at && from ? from(*at) : PenButtonWay{};
      if (way.dragStart <= 0 || (pen.phase == PenPhase::hover && !way.chromium)) return {};
      // A pen that never said its lift is given up as elsewhere, not lifted here.
      if (const auto place = pen_.place(); place != RemotePen::Place::away) (void)as(pen, place == RemotePen::Place::down ? PenPhase::cancel : PenPhase::out);
      if (pen.phase == PenPhase::down) { std::lock_guard lock(mutex_); stroke_ = ButtonStroke{pen, *at, pen, way}; }
      return penMouse("move", pen);
    }
    if (!stroke) return {};
    if (pen.phase == PenPhase::up) {
      if (stroke->dragging) {
        { std::lock_guard lock(mutex_); if (stroke_) stroke_->last = pen; }
        // A drag right after the pen itself had touched something, all of whose movements the program passed over: let go only once it
        // listens to the mouse again, and after a movement, one pixel and back, that shows it the drag it missed.
        if (const auto listens = pen_.lastSaid() + penMouseRest; stroke->way.chromium && stroke->moved < listens) {
          if (const auto rest = listens - std::chrono::steady_clock::now(); rest > std::chrono::steady_clock::duration::zero()) std::this_thread::sleep_for((std::min<std::chrono::steady_clock::duration>)(rest, penMouseRest));
          PenInput beside = pen; beside.x += (beside.x < 0.5 ? 1.0 : -1.0) / (std::max)(1L, area.right - area.left - 1);
          bool goesOn; { std::lock_guard lock(mutex_); goesOn = stroke_.has_value(); }
          if (goesOn) { (void)penMouse("move", beside); std::this_thread::sleep_for(std::chrono::milliseconds(20)); }
        }
        return endStroke();
      }
      { std::lock_guard lock(mutex_); stroke_.reset(); }
      PenInput hover = stroke->down; hover.pressure.reset();
      return as(hover, PenPhase::hover) && as(stroke->down, PenPhase::down) && as(stroke->down, PenPhase::up);
    }
    if (!at) return false;
    if (!stroke->dragging) {
      if (std::abs(at->x - stroke->at.x) < stroke->way.dragStart && std::abs(at->y - stroke->at.y) < stroke->way.dragStart) return true;
      // A drag from before the press on, so that whoever ends it lets go; one that was ended while the button went down lets go here.
      { std::lock_guard lock(mutex_); if (!stroke_) return true; stroke_->dragging = true; }
      const bool pressed = penMouse("button", stroke->down, true); bool ended;
      { std::lock_guard lock(mutex_); ended = !stroke_; if (!pressed) stroke_.reset(); }
      if (ended && pressed) return penMouse("button", stroke->down, false);
      if (!pressed) return false;
    }
    {
      std::lock_guard lock(mutex_); if (!stroke_) return true; stroke_->last = pen;
      if (at->x != stroke_->place.x || at->y != stroke_->place.y) { stroke_->place = *at; stroke_->moved = std::chrono::steady_clock::now(); }
    }
    return penMouse("move", pen);
  }
  static constexpr std::chrono::milliseconds holdLongest{2500};
  // True: a movement while the pointer is held, which nobody injects. A button or wheel returns once the hold is over.
  bool heldPointer(const std::string& kind) {
    const bool moves = kind == "move" || kind == "moveRelative";
    if (!moves && kind != "button" && kind != "wheel") return false;
    std::unique_lock lock(holdMutex_);
    const auto held = [this] { return std::chrono::steady_clock::now() < holdUntil_; };
    if (moves) return held();
    while (held()) { const auto until = holdUntil_; holdEnded_.wait_until(lock, until); }
    return false;
  }
  std::mutex holdMutex_; std::condition_variable holdEnded_; std::chrono::steady_clock::time_point holdUntil_{};
  // virtualKey: the scan code was filled in here; Windows keeps the sent virtual key.
  struct Key { WORD scan; bool extended; bool virtualKey = false; };
  // The keypad's digits and point by scan code (0x47 to 0x53 without E0, less - and +).
  static bool keypad(const Key& key) { return !key.virtualKey && !key.extended && key.scan >= 0x47 && key.scan <= 0x53 && key.scan != 0x4a && key.scan != 0x4e; }
  void tapNumLock() {
    const Key lock{0x45, false};
    INPUT press = keyInput(VK_NUMLOCK, lock, false), release = keyInput(VK_NUMLOCK, lock, true);
    if (inject_(press) != 1) return;
    if (inject_(release) != 1) { keys_[VK_NUMLOCK] = lock; releaseFailed(); }
  }
  static INPUT keyInput(WORD vk, const Key& key, bool up) {
    const bool byScan = key.scan && !key.virtualKey;
    INPUT input{}; input.type = INPUT_KEYBOARD; input.ki.wVk = byScan ? 0 : vk; input.ki.wScan = key.scan;
    input.ki.dwFlags = (byScan ? KEYEVENTF_SCANCODE : 0) | (key.extended ? KEYEVENTF_EXTENDEDKEY : 0) | (up ? KEYEVENTF_KEYUP : 0);
    return input;
  }
  // Checking pending and releasing must share the input lock. Otherwise an
  // old retry could observe true, wait, then release a newly accepted press.
  void resetLocked() {
    for (auto it = keys_.begin(); it != keys_.end();) { const auto [vk, key] = *it; INPUT input = keyInput(vk, key, true); if (inject_(input) == 1) it = keys_.erase(it); else ++it; }
    for (auto it = buttons_.begin(); it != buttons_.end();) { const auto& button = *it; INPUT input{}; input.type = INPUT_MOUSE; remotePointerButtonInput(input.mi, button, false); if (inject_(input) == 1) it = buttons_.erase(it); else ++it; }
    if (textUnit_) { INPUT input{}; input.type = INPUT_KEYBOARD; input.ki.wScan = *textUnit_; input.ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP; if (inject_(input) == 1) textUnit_.reset(); }
    releasePending_ = !keys_.empty() || !buttons_.empty() || textUnit_.has_value();
    releaseWake_.notify_one();
  }
  // The interactive worker can be blocked waiting for its next pipe command.
  // A failed key/button release must not depend on that command arriving. This
  // helper sleeps indefinitely when there is no failed release, and never
  // retries presses or switches the worker's Windows desktop.
  void releaseFailed() { releasePending_ = true; releaseWake_.notify_one(); }
  void retryReleases() {
    std::unique_lock lock(mutex_);
    while (!releaseClosing_) {
      releaseWake_.wait(lock, [this] { return releaseClosing_ || releasePending_; });
      if (releaseClosing_ || releaseWake_.wait_for(lock, std::chrono::milliseconds(25), [this] { return releaseClosing_; })) break;
      lock.unlock(); retry(); lock.lock();
    }
  }
  Injector inject_;SigninEnterBatch signinEnter_;bool enterTapAwaitingUp_=false;RemotePointerBounds bounds_; RemoteTouch touch_; RemotePen pen_; bool releasePending_ = false; std::mutex mutex_; std::optional<POINT> aimed_; std::map<WORD, Key> keys_; std::set<std::string> buttons_; std::optional<WORD> textUnit_; RECT area_{}, picture_{};
  std::condition_variable releaseWake_; bool releaseClosing_ = false; std::thread releaseWorker_;
  std::function<bool()> numLock_; bool shiftLifted_ = false;
  std::function<PenButtonWay(POINT)> penButton_; std::optional<ButtonStroke> stroke_;
};
class Agent {
 public:
  using Status = std::function<void(const std::wstring&)>;
  explicit Agent(Status status, AgentBridge* bridge = nullptr, AgentBridge::Send local = {}, BrokerConnectionStatus* brokerStatus = nullptr) : status_(std::move(status)), bridge_(bridge), local_(std::move(local)), brokerStatus_(brokerStatus), input_(bool(local_)) {}
#ifdef MULTITAP_TRACK_SOURCE_TEST
  Agent(Status status,AgentBridge::Send local,RemoteInput::Injector injector,TrackSourcePipeline::Monitors monitors,TrackSourcePipeline::CaptureFactory capture,RemotePointerBounds bounds)
      :status_(std::move(status)),local_(std::move(local)),input_(std::move(injector),true,std::move(bounds)),trackMonitors_(std::move(monitors)),trackCapture_(std::move(capture)){}
#endif
#ifdef MULTITAP_INPUT_LATENCY_TEST
  // The actual worker control/injection path with a substituted injector and
  // no capture: binds the session exactly as stream() does before capture.
  Agent(Status status,AgentBridge::Send local,RemoteInput::Injector injector,RemotePointerBounds bounds,TouchInjectionBackend touch={},PenInjectionBackend pen={})
      :status_(std::move(status)),local_(std::move(local)),input_(std::move(injector),true,std::move(bounds),std::move(touch),{},std::move(pen)){}
  void inputLatencyTestStream(const Json& start,RECT area){stopStream();sessionId_=start.get("sessionId").string();inputLatency_.configure(start);configureCursor(start,area);configureCursorEcho(start);configureBackground(start);textInput_=textInputSessionRequested(start);touchInput_=touchInputSessionRequested(start);edgeGrab_=edge::edgeGrabSessionRequested(start);penInput_=penInputSessionRequested(start);relativeMouse_=relativeMouseSessionRequested(start);input_.area(area);streamStop_=false;active_=true;stopped_=false;}
  // background-video-v1: whether the capture runs at the hidden pace, and whether the next picture is an IDR.
  bool backgroundTestHidden()const{return streamBackground_.load();}
  bool backgroundTestGranted()const{return backgroundGranted_.load();}
  // cursor-echo-v1: the request the capture's poller follows (0 none).
  uint32_t cursorTestEchoRequest()const{return cursorEchoRequest_.load();}
  bool cursorTestEchoGranted()const{return cursorEchoGranted_.load();}
  const cursor::ComposeRequest& cursorTestCompose()const{return cursorCompose_;}
  bool textInputTestEnabled()const{return textInput_;}
  bool touchInputTestEnabled()const{return touchInput_;}
  bool penInputTestEnabled()const{return penInput_;}
  bool edgeGrabTestEnabled()const{return edgeGrab_;}
  bool edgeGrabTestHeld(){return input_.edgeHeld();}
  std::function<void(const edge::Asked&)> edgeGrabTestLook;  // in place of the look at this PC's screen
  size_t touchTestHeld(){return input_.touchHeld();}
  RemotePen::Place penTestPlace(){return input_.penPlace();}
  InputLatencySession& inputLatencyTestState(){return inputLatency_;}
  cursor::InjectedPointer::Mark cursorTestMark()const{return cursorInput_.read();}
  bool cursorTestResend()const{return cursorResend_;}
  bool cursorTestSeparated()const{return cursorSeparated_;}
#endif
  // late-answer-v1: first of all nothing answers through this Agent any more (lateSend_).
  ~Agent() { {std::lock_guard lock(lateSend_->mutex);lateSend_->agent=nullptr;} stop(); speakerMute_.end(); }
  // speaker-mute-v1 (speaker_mute.hpp), the session worker only. What the worker's start restored (an
  // earlier worker's leftovers) is journalled with this session's first stream; the session's end gives
  // back whatever this worker muted, before the worker reports its stop.
  void speakerMuteRecovered(std::vector<uint32_t> values) { std::lock_guard lock(speakerRecoveredMutex_); speakerRecovered_ = std::move(values); }
  void speakerMuteEnd() noexcept { speakerMute_.end(); }
  // virtual-speaker-v1 (virtual_speaker.hpp), the session worker only: the service has to know whose Windows' output is.
  void speakerWhose() noexcept { soundOutputs_.whose(); }
  // file-drop-v1, the session worker only: the desktop pixel of a place on the picture the client sees (of output `track` when there are
  // several), and the client's pointer on hold while files are put down there.
  std::optional<POINT> dropPoint(double x, double y, const std::string& track) {
    if (const auto input = trackInput_.load()) return input->place(track, x, y);
    return track.empty() ? input_.place(x, y) : std::nullopt;
  }
  // The service holds what it would hand to its SYSTEM injector (system_input.hpp), this process what it injects itself.
  void holdPointer(bool held) {
    input_.holdPointer(held);
    std::string session; { std::lock_guard lock(inputSessionMutex_); session = inputSession_; }
    if (!local_ || bridge_ || session.empty()) return;
    try { text(std::string("{\"type\":\"") + sysinput::controlHold + "\",\"sessionId\":" + jsonQuote(session) + ",\"on\":" + (held ? "true" : "false") + '}'); } catch (...) {}
  }
  // Set before starting this agent; called only on a failed capture path.
  void captureDiagnostic(std::function<void(uint32_t,uint32_t)> sink){captureDiagnostic_=std::move(sink);}
  // layout-keep-v1 (layout_keep.hpp), the session worker only; set before its first stream. Called on a capture thread, which
  // every start, resize and stop of a stream joins first.
  void keepLayout(LayoutKeeper keeper){layoutKeeper_=std::move(keeper);}
  void start(Credentials credentials) { stop(true); credentials_ = std::move(credentials); updater_.reset(); if (hostUpdateEnvironment_) updater_ = std::make_unique<HostUpdater>(hostUpdateEnvironment_(credentials_.origin), [this](const std::string& message) { text(message); }); power_.reset(); if (hostPowerEnvironment_) power_ = std::make_unique<HostPower>(hostPowerEnvironment_(), [this](const std::string& message) { text(message); }); closing_ = false; stopped_ = false; worker_ = std::thread([this] { run(); }); }
  // reload: the service connects again right after (a new registration or
  // server), so the status says the connection is being prepared, not
  // stopped. Only the call that stops a running agent changes the status:
  // the destructor after a reload stop leaves the next connection's alone.
  // closing_: this stop ends the channel on purpose (the relay drops a Host that sent host.closing without a close frame, and
  // WinHTTP reports that as 12152): it is not recorded as a lost channel (hostAction 241), which every clean stop did before.
  void stop(bool reload = false) { closing_ = true; closingNotice("service_stopping");if(bridge_)bridge_->stopMainAdapters(); caretEnd(); cursorEchoEnd(); const bool running = !stopped_.exchange(true); if(brokerStatus_&&running){if(reload)brokerStatus_->preparing();else brokerStatus_->stop();}streamStop_ = true; input_.reset(); closeTransport(); if (worker_.joinable()) worker_.join(); joinDiagnostics(); stopStream(); if (updater_) updater_->stop(); if (power_) power_->stop(); for (int i = 0; i < 10 && input_.pending(); i++) { input_.retry(); std::this_thread::sleep_for(std::chrono::milliseconds(10)); } }
  // Service mode only (set before start): remote Host program update over
  // this authenticated channel, downloading from the configured origin.
  void enableHostUpdate(std::function<HostUpdateEnvironment(const std::wstring& origin)> environment) { hostUpdateEnvironment_ = std::move(environment); }
  // Service mode only (set before start): PC power over this channel (pc-power-v1).
  void enableHostPower(std::function<HostPowerEnvironment()> environment) { hostPowerEnvironment_ = std::move(environment); }
  // host-machine-v1: called once from the channel thread when the server refuses this machine.
  void onMachineChanged(std::function<void()> changed) { machineChanged_ = std::move(changed); }
  bool connected() const { return socket_.load() != nullptr; }
  void announceCapabilities() { if(bridge_)enqueue({true,{},true}); }
#ifdef MULTITAP_AGENT_PUBLICATION_TEST
  void publicationTestOpen(){std::lock_guard lock(queueMutex_);queueClosed_=false;stopped_=false;}
  // A worker's tiles opt-in state for a session (what its capture loop reads).
  bool losslessTestRequested(const std::string& session)const{return losslessRequested(session);}
  bool losslessMovesTestRequested(const std::string& session)const{return losslessMoves(session);}
  uint64_t losslessResyncTestCount(const std::string& session)const{return losslessResync(session);}
  bool losslessKeepTestRequested(const std::string& session)const{return losslessKeep(session);}
  uint32_t publicationTestTilesLost(){return tilesLostRequested_.load();}
  bool publicationTestTilesHeld(){return tilesHoldRequested_.load();}
  // The send loop's diagnostics step, and the wait the connection end does.
  void diagnosticsTestTick(){collectDiagnostics();}
  void diagnosticsTestJoin(){joinDiagnostics();}
  void publicationTestBoot(BootTimeline& timeline){boot_=&timeline;}
  bool publicationTestDrain(const std::function<bool(bool,const std::vector<uint8_t>&)>& sink){
    for(;;){Outgoing packet;{std::lock_guard lock(queueMutex_);if(!queue_.pop(packet))return true;}if(!publishOutgoing(packet,sink))return false;}
  }
  // The actual WebSocket write path (fragmenting) with a substituted
  // WinHttpWebSocketSend: (type, bytes, count) -> Win32 error.
  using RawSend=std::function<DWORD(WINHTTP_WEB_SOCKET_BUFFER_TYPE,const uint8_t*,DWORD)>;
  bool publicationTestWrite(const RawSend& raw){
    for(;;){Outgoing packet;{std::lock_guard lock(queueMutex_);if(!queue_.pop(packet))return true;}
      if(!publishOutgoing(packet,[&](bool text,const std::vector<uint8_t>& bytes){return sendWebSocketMessage(raw,text,bytes.data(),bytes.size())==NO_ERROR;}))return false;}
  }
  bool publicationTestClosed(){std::lock_guard lock(queueMutex_);return queueClosed_;}
  std::string publicationTestHeartbeatCapabilities(){return heartbeatCapabilities();}
  bool publicationTestIdleStep(std::chrono::milliseconds age,const std::function<bool(bool,const std::vector<uint8_t>&)>& sink){
    Outgoing packet; bool found;
    {std::lock_guard lock(queueMutex_);found=queue_.pop(packet);}
    const auto now=Clock::now();
    heartbeatCapabilities_.at=now-age;
    return publishSenderStep(found?&packet:nullptr,sink,[&]{return now;});
  }
  bool publicationTestAwaitingKeyFrame(){std::lock_guard lock(queueMutex_);return queue_.awaitingKeyFrame();}
  // Queues the host-closing-v1 notice as a negotiated close would (no socket here).
  bool publicationTestClosingNotice(const char* reason){if(!closingNegotiated_)return false;queueClosingNotice(reason,false);return true;}
  bool publicationTestKeyFrameRequested(){return keyFrameRequested_.load();}
  uint64_t publicationTestRecoverRequested(){return recoverRequested_.load();}
  bool publicationTestResourcesUptime(){return resourcesUptime_.load();}
  std::shared_ptr<UdpProbeLeg> publicationTestUdpLeg(){return udpProbe_.load();}
  // host-resume-v1: run()'s end of a channel and the start of the next one, without WinHTTP.
  void publicationTestChannelLost(const char* failure){closeTransport(failure);channelEnded(failure);}
  // The sender's write failed before run() closed the channel (the order a dark network gives a waiting write).
  void publicationTestSendFailedThenLost(){sendFailed(ERROR_WINHTTP_CONNECTION_ERROR);closeTransport("transport_closed");channelEnded("transport_closed");}
  void publicationTestNewChannel(){{std::lock_guard lock(queueMutex_);queueClosed_=false;}channelState();}
  // How many capabilities acknowledgements were written to the Host record (hostAction 291).
  uint32_t publicationTestAckRecords()const{return capabilityAckRecords_.load();}
  // Restart recovery: run()'s wait after a channel end, and a dial that got through.
  uint32_t publicationTestChannelEndWait(uint32_t remoteCloseCode){return channelEndWait(remoteCloseCode);}
  // run()'s wait after the channel ended with this receive error and peer close status (its first close already made).
  uint32_t publicationTestEndWait(DWORD receiveError,uint32_t remoteCloseCode){return channelEndWait(remoteCloseCode,channelLost(receiveError,remoteCloseCode));}
  void publicationTestDialed(){reconnectWait_.connected();}
#endif
  void localControl(const std::string& bytes) { control(bytes); }
  void localTrackStart(const Json& command,TrackSourcePlan plan){
    if(!local_||bridge_||plan.sessionId!=command.get("sessionId").string()||plan.topology!=command.get("topologyEpoch").number())
      throw std::runtime_error("Invalid bound track session");
    stopStream();sessionId_=plan.sessionId;observability_.configure(command);input_.area(plan.inputArea);systemInputNow_=false;watchReach(plan.sessionId);
    // relative-mouse-tracks-v1 / cursor-compose-v1: 게임 마우스 on independent outputs.
    auto input=std::make_shared<TrackSourceInput>(plan,relativeMouseTrackSessionRequested(command));trackInput_.store(input);
    cursorCompose_.configure(cursor::composeTrackSessionRequested(command),plan.sessionId);
    streamStop_=false;active_=true;stopped_=false;
    const bool sizesV2=streamSizeV2(command);
    // cursor-tracks-v1: only a session.start carrying both granted markers.
    const bool cursorSeparated=cursor::trackSessionRequested(command);
    // speaker-mute-v1 (speaker_mute.hpp): only a command carrying the broker's marker (a physical PC).
    const bool speakerMute=speakerMuteSessionRequested(command);
    // bitrate-adaptive-tracks-v1: the service sends the outputs' shares (stream.tracks.bitrate).
    const bool adaptiveRate=adaptiveTracksBitrateRequest(command).adaptive;
    {std::lock_guard lock(trackRateMutex_);trackRates_.reset();trackRepairs_={};}
    capture_=std::thread([this,plan=std::move(plan),input,sizesV2,cursorSeparated,speakerMute,adaptiveRate]{
      // Destroyed after the pipeline that asks it.
      LayoutKeep layoutKeep(layoutKeeper_,[this](uint32_t value){if(captureDiagnostic_)captureDiagnostic_(layoutKeepRecordStage,value);});
      std::thread audio;std::atomic<bool> audioGo{false},audioEnabled{false};std::shared_ptr<TrackSourcePipeline> pipeline;bool announced=false;
      // Whether the stream was told to stop before its own cleanup below says so: such an end is no failure.
      std::optional<bool> stopAsked;
      const auto ended=[&](const char* what){
        if(stopAsked.value_or(streamStop_)||stopped_||!captureDiagnostic_)return;
        try{
          uint32_t code=streamCaptureFailureCode(what);if(!code)if(const uint32_t result=wgcFailureCode(what);result&0x80000000u)code=result;
          captureDiagnostic_(announced?trackCaptureRunStage:trackCaptureStartStage,code);
          // Stage 250 for each output: the monitors as Windows reports them now, for an output that was not there.
          std::optional<std::vector<CaptureMonitor>> seen;try{seen=currentCaptureMonitors();}catch(...){ }
          for(const auto& output:plan.outputs)if(output.capture.monitors.size()==1){const auto& own=output.capture.monitors.front();captureDiagnostic_(captureTopologyRecordStage,captureTopologyObservation(own,seen,currentDisplayModeRect(own.name),false));}
        }catch(...){ }};
      speakerMuteFlush();
      try{
        StreamPowerActivity power;StreamPriority priority;Runtime runtime;
        struct CaptureCleanup{
          std::atomic<bool>& stop;std::atomic<bool>& go;std::thread& audio;std::shared_ptr<TrackSourcePipeline>& pipeline;std::optional<bool>& asked;
          ~CaptureCleanup(){asked=stop.exchange(true);go=true;if(audio.joinable())audio.join();pipeline.reset();}
        }cleanup{streamStop_,audioGo,audio,pipeline,stopAsked};
        const auto beginning=Clock::now();
        const auto micros=[beginning]{return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-beginning).count());};
        // audio-opus-tracks-v1 (opus_audio.hpp): Opus where the broker granted it
        // and the encoder starts; otherwise PCM, and the metadata says which.
        std::optional<OpusAudioEncoder> opusEncoder;if(plan.audio&&plan.audioOpus)opusEncoder=OpusAudioEncoder::create();
        auto sent=plan;sent.audioOpus=opusEncoder.has_value();
        std::promise<bool> audioReady;auto ready=audioReady.get_future();
        if(plan.audio)audio=std::thread([this,session=plan.sessionId,beginning,&audioGo,&audioEnabled,&pipeline,promise=std::move(audioReady),opus=std::move(opusEncoder),speakerMute]()mutable{
          const auto com=CoInitializeEx(nullptr,COINIT_MULTITHREADED);bool announced=false;
          // speaker_mute.hpp: with the marker the capture is process loopback where Windows has it, and
          // only that capture lets this worker's session mute the PC's default endpoint.
          const AudioProcessCapture speaker=speakerMute_.hooks();
          std::optional<OutputWatch> outputs;if(local_)outputs.emplace(soundOutputAccess(session));
          try{check(com,"Track audio COM");Loopback loopback(speakerMute?&speaker:nullptr);if(!loopback.available())audioCaptureRecord(loopback.failureRecord());promise.set_value(true);announced=true;
            while(!audioGo&&!streamStop_)std::this_thread::sleep_for(std::chrono::milliseconds(2));
            if(!streamStop_&&audioEnabled)loopback.run(streamStop_,beginning,[this,&pipeline](std::vector<uint8_t> bytes){if(auto packet=pipeline->audio(bytes))enqueue({false,std::move(*packet)});},nullptr,opus?&*opus:nullptr,[this](uint32_t value){audioCaptureRecord(value);},outputs?&*outputs:nullptr);
          }catch(...){if(!announced)promise.set_value(false);report(L"소리 캡처를 사용할 수 없습니다.");}
          if(SUCCEEDED(com))CoUninitialize();
        });
        // The metadata says sound also where Windows has no device now, or none within this wait: the relay and the client take no
        // sound packet of a stream whose metadata said that there is none, and one that comes during the stream is captured (Loopback::run).
        const bool available=plan.audio&&(ready.wait_for(std::chrono::seconds(3))!=std::future_status::ready||ready.get());
        // track-settle-v1 (track_source.hpp): Windows may have moved the outputs since the change was confirmed, or laid its
        // displays out again (layout-keep-v1). Right before the captures are made: the sound may have taken a while.
        {std::function<std::vector<CaptureMonitor>()> monitors=currentCaptureMonitors;
#ifdef MULTITAP_TRACK_SOURCE_TEST
         if(trackMonitors_)monitors=trackMonitors_;
#endif
         uint32_t waited=0;std::vector<std::pair<uint8_t,RECT>> moved;
         {LayoutKeep::Look look(layoutKeep,LayoutPlace::start,[this]{return streamStop_||stopped_;});moved=settleTrackSources(sent,monitors,currentDisplayModeRect,streamStop_,look,&waited);}
         for(const auto& [id,rect]:moved){input->follow(id,rect,[this](RECT area){input_.area(area);});
           if(captureDiagnostic_)try{captureDiagnostic_(41,(uint32_t(std::min<LONG>(rect.right-rect.left,0xffff))<<16)|uint32_t(std::min<LONG>(rect.bottom-rect.top,0xffff)));}catch(...){ }}
           if(waited&&captureDiagnostic_)try{captureDiagnostic_(trackSettledStage,waited);}catch(...){ }}
#ifdef MULTITAP_TRACK_SOURCE_TEST
        if(trackMonitors_&&trackCapture_)pipeline=std::make_shared<TrackSourcePipeline>(sent,available,micros,trackMonitors_,trackCapture_,currentDisplayModeRect,captureDiagnostic_);else
#endif
        pipeline=std::make_shared<TrackSourcePipeline>(sent,available,micros,currentCaptureMonitors,windowsTrackCapture,currentDisplayModeRect,captureDiagnostic_);
        if(local_)try{pipeline->enableOutputUsage();}catch(...){ }
        if(adaptiveRate)pipeline->adaptiveRate();
        if(observability_.enabled())pipeline->enableObservability();
        if(cursorSeparated)pipeline->enableCursor([this,session=plan.sessionId]{return cursorIds_.next(session);});
        // capture_follow.hpp: an output followed an application's mode change;
        // input maps onto its new rectangle. Fixed record as for one output
        // (hostAction 200 stage 241, error = width<<16|height), at most every 10 s.
        pipeline->stopWhen(streamStop_);pipeline->keepLayout(layoutKeep);
        pipeline->onFollow([this,input,followRecordedAt=Clock::time_point{}](uint8_t id,RECT rect)mutable{
          input->follow(id,rect,[this](RECT area){input_.area(area);});
          const auto now=Clock::now();
          if(captureDiagnostic_&&(followRecordedAt==Clock::time_point{}||now-followRecordedAt>=std::chrono::seconds(10))){followRecordedAt=now;try{captureDiagnostic_(41,(uint32_t(std::min<LONG>(rect.right-rect.left,0xffff))<<16)|uint32_t(std::min<LONG>(rect.bottom-rect.top,0xffff)));}catch(...){ }}
        });
        // Secure desktop (track_source.hpp): a UAC prompt of this unlocked session no longer ends a stream of
        // independent outputs. Stage 244 records as for one output (1 notice, 2 returned, 3 locked, 4 limit).
#ifdef MULTITAP_TRACK_SOURCE_TEST
        if(trackDesktop_)pipeline->secureDesktop(*trackDesktop_);
#endif
        // Each output shows its own SYSTEM helper's frames of the prompt, or the notice (secure_desktop_tracks.hpp).
        // Only the service's own user worker asks for helpers; the service routes the client's input to them.
        const bool secureCapable=bool(local_)&&!bridge_&&!plan.sessionId.empty();
        const auto secureRecord=[this](uint32_t error){if(captureDiagnostic_)try{captureDiagnostic_(secureDesktopNoticeStage,error);}catch(...){ }};
        std::array<std::shared_ptr<secure::worker::Mapping>,secure::trackOutputs> secureMappings;std::array<RECT,secure::trackOutputs> secureRects{};
        secure::TrackSwitches::Env secureEnv;
        secureEnv.send=[this,secureCapable](const std::string& packet){if(secureCapable)text(packet);};
        secureEnv.owned=[&secureRects](size_t n){return n<secure::trackOutputs?secure::worker::ownedOutputForRect(secureRects[n]):std::optional<secure::OwnedOutput>{};};
        secureEnv.record=secureRecord;
        // hostAction 200 stage 246: what a helper that ended counted of its input. Counts only.
        secureEnv.counts=[this](const secure::ipc::InputCounts& counts){
          if(!captureDiagnostic_)return;
          const auto put=[&](uint32_t kind,uint32_t value,bool always=false){if(value||always)try{captureDiagnostic_(secure::inputRecordStage,secure::input246(kind,value));}catch(...){ }};
          put(secure::input246Received,counts.received,true);put(secure::input246Injected,counts.injected);put(secure::input246Dropped,counts.dropped);
          put(secure::input246Refused,counts.refused);put(secure::input246SendFailed,counts.sendFailed);if(counts.sendFailed)put(secure::input246LastError,counts.lastError);
        };
        secureEnv.toNv12=[](const uint8_t* bgra,uint8_t* nv12,int width,int height){bgraToNv12(bgra,nv12,width,height);};
        secure::TrackSwitches secureSwitches(plan.sessionId,{trackSecureSeq_[0].load(),trackSecureSeq_[1].load()},std::move(secureEnv));
        const auto secureEnded=[&]{
          secureSwitches.ended();
          for(size_t n=0;n<secure::trackOutputs;++n){secureMappings[n].reset();(void)trackSecureTakeGrant(n);trackSecureDenied_[n]=0;trackSecureSeq_[n].store(secureSwitches.seq(n));}
        };
        // Declared after everything the hooks use and destroyed before it: the helpers are stopped here, and the
        // pipeline (which outlives this scope's locals) no longer calls back.
        struct SecureGuard{std::function<void()> ended;std::shared_ptr<TrackSourcePipeline>& pipeline;~SecureGuard(){try{ended();}catch(...){ }try{if(pipeline)pipeline->onSecure({});}catch(...){ }}} secureGuard{secureEnded,pipeline};
        {
          TrackSecureHooks hooks;hooks.record=secureRecord;hooks.ended=secureEnded;
          hooks.still=[&](size_t n,const OwnedTrackSource& output,SecureDesktopNotice::Clock::time_point now)->TrackSecureStill{
            if(n>=secure::trackOutputs)return {};
            secureRects[n]=output.capture.bounds;
            if(auto grant=trackSecureTakeGrant(n)){
              const uint32_t seq=grant->seq;
              if(auto mapping=secure::worker::mapGrant(std::move(*grant))){if(secureSwitches.attach(n,std::shared_ptr<const uint8_t>(mapping,mapping->view),mapping->width,mapping->height,seq))secureMappings[n]=std::move(mapping);}
              else secureSwitches.denied(n,seq);
            }
            if(const uint32_t denied=trackSecureDenied_[n].exchange(0))secureSwitches.denied(n,denied);
            const auto still=secureSwitches.tick(n,output.media.width,output.media.height,now,secureCapable);
            return TrackSecureStill{still.nv12,still.hold,still.real,still.key};
          };
          pipeline->onSecure(std::move(hooks));
        }
        text(trackSourceInfo(sent,available));announced=true;audioEnabled=available;audioGo=true;
        auto measured=Clock::now(),next=measured;FramePacer pacer;FrameCap cap;
        Clock::time_point lastWork{};  // last tick that emitted media
        cursor::PointerAsk pointerAsk;  // worker.pointer.absent (pointer_device.hpp), as for one output
        while(!streamStop_&&!stopped_){
          const auto began=Clock::now();
          if(local_&&pointerAsk.due(hostMonotonicUs()))text("{\"type\":\"worker.pointer.absent\",\"sessionId\":"+jsonQuote(plan.sessionId)+'}');
          // tracks-resume-v1: the relay restarts every output at an IDR after a resume.
          if(keyFrameRequested_.exchange(false))pipeline->keyFrame();
          {std::lock_guard lock(trackRateMutex_);
            for(auto& repair:trackRepairs_)if(repair){pipeline->repair(*repair);repair.reset();}}
          if(auto rates=takeTrackRates())pipeline->retarget(rates->first,rates->second);
          pipeline->lossless(losslessRequested(plan.sessionId),losslessMoves(plan.sessionId),losslessResync(plan.sessionId));pipeline->composeRequested(cursorCompose_.wanted());
          auto packets=pipeline->step();if(pipeline->keysReady())input->encodedReady();
          if(!packets.empty())lastWork=began;
          for(auto& packet:packets){if(streamStop_||stopped_)break;enqueue({false,std::move(packet)});}
          if(local_&&!streamStop_&&!stopped_)try{for(const auto& usage:pipeline->takeOutputUsage()){const auto packet=encoderUsagePacket({plan.sessionId,plan.topology,usage});if(!packet.empty())text(packet);}}catch(...){ }
          const auto now=Clock::now();const auto milliseconds=std::chrono::duration_cast<std::chrono::milliseconds>(now-measured).count();
          if(milliseconds>10000)throw std::runtime_error("Track capture stalled");
          if(milliseconds>=1000){text(observedWorkerStats(pipeline->stats(uint32_t(milliseconds)),pipeline->takeReadbackObservation()));measured=now;}
          // The secure desktop shows: stills at their own pace, not the captures' frame events.
          if(pipeline->secureActive()){
            if(const auto wait=pipeline->secureWait();wait.count()>0)std::this_thread::sleep_for(wait);
            else{
              // A helper streams: the next tick starts with its next frame (or after 16 ms on a still prompt).
              HANDLE events[secure::trackOutputs]{};DWORD count=0;for(const auto& mapping:secureMappings)if(mapping&&mapping->event.value)events[count++]=mapping->event.value;
              if(count)WaitForMultipleObjects(count,events,FALSE,16);else std::this_thread::sleep_for(std::chrono::milliseconds(16));
            }
            next=Clock::now();continue;
          }
          // A newly composed frame of any output starts the next tick at once
          // (re-phasing the schedule), never sooner than the frame-rate cap
          // after the last tick that emitted media.
          const auto period=std::chrono::microseconds(1000000/pipeline->captureFps());
          next+=period;if(next<now)next=now;
          auto wakeEvents=pipeline->frameEvents();if(inputWake_.handle)wakeEvents.push_back(inputWake_.handle);
          if(pacer.wait(next,wakeEvents,cap.earliest(lastWork,period)))next=Clock::now();
        }
      }catch(const std::exception& error){
        // A locked session (and a notice at its limit) ends as for one output: no_interactive_session, which the
        // client explains, not capture_failed ("Host가 화면을 준비하지 못했어요").
        ended(error.what());
        const std::string reason=std::string_view(error.what())==secureDesktopUnavailable?"no_interactive_session":streamCapturePublicFailure(error.what(),"capture_failed",sizesV2);
        try{if(active_&&!stopped_)text("{\"type\":\"stream.unavailable\",\"sessionId\":"+jsonQuote(plan.sessionId)+",\"reason\":"+jsonQuote(reason)+'}');}catch(...){ }}
      catch(...){ended("");try{if(active_&&!stopped_)text("{\"type\":\"stream.unavailable\",\"sessionId\":"+jsonQuote(plan.sessionId)+",\"reason\":\"capture_failed\"}");}catch(...){ }}
      streamStop_=true;audioGo=true;if(audio.joinable())audio.join();input->close();input_.reset();active_=false;
    });
  }
  void suspendStreaming() { stopStream(); }
  // sound-over-size-v1 (stream_sound.hpp): the same for a new size of the single picture; its sound goes on meanwhile.
  void suspendForSize() { sound_.keep(); stopStream(true, true); }
  // lock-stream-v1 (lock_stream.hpp): the lock screen instead of the capture of `command`, the stream's own start. Nothing
  // where it shows already, or where the stream is not one that may.
  void lockScreen(const Json& command) { if (!bridge_ && local_ && lockstream::requested(command) && !(lockShown_ && !streamStop_ && sessionId_ == command.get("sessionId").string())) stream(command, lockstream::Show::lockScreen); }
  // The same for a desktop whose display could not be prepared after the unlock: its primary display as it is, in the picture that
  // the stream has.
  void desktopAsItIs(const Json& command) { if (!bridge_ && local_ && lockstream::requested(command)) stream(command, lockstream::Show::asItIs); }
  bool lockShown() const { return lockShown_; }
  // That display is tried once more while the loop above goes on. The command loop that would hear of a key frame is busy with it, and the client
  // needs one: it showed no picture from its request for a size until that was refused. So there is one every second meanwhile.
  void lockPreparing(bool on) { lockPreparing_ = on; }
  // What a marked stream asks Windows: this session is unlocked; its own desktop has the input; the primary display, drawn into a
  // picture of that size, and where it lies; and for Windows' clock (takeClockAway) what is in front, whether the display is
  // off, and how it is woken and the clock taken away. Tests have a Windows of their own.
  struct LockLook { std::function<bool()> unlocked = ownSessionUnlocked, desktop = interactiveDesktopAvailable; std::function<bool(std::vector<uint8_t>&, int, int, RECT&)> picture; std::function<lockstream::Front()> front; std::function<bool()> dark; std::function<void()> wake, press; };
  void lockLook(LockLook look) { lockLook_ = std::move(look); }
  // media_warmup.hpp: the session worker calls this before it prepares the
  // display of a single-output start; the stream's capture takes the device.
  void warmMedia(bool audio) { captureService_.begin(openCaptureService); captureDevices_.warm(audio); }
 private:
  // capture_service_hold.hpp: Windows' capture service stays up from the warm-up until this worker ends.
  CaptureServiceHold captureService_;
  // media_warmup.hpp: the device the next capture of this worker starts with.
  CaptureDevices captureDevices_{windowsCaptureDeviceAccess()};
  using Outgoing = OutgoingPacket;
  // Adaptive bitrate (docs/adaptive-bitrate.md): the socket owner runs the
  // controller; the encoder owner applies a requested target of its session.
  AdaptiveBitrateSession adaptive_;
  std::atomic<int> requestedBitrate_{0}, autoBitrate_{0}; std::string autoSession_;
  // media_start_stages.hpp: the session whose start stages this worker has sent (its capture thread's alone; one runs at a time).
  std::string mediaStagesSession_;
  // stream.tracks.bitrate: the latest shares (topology, output id -> bitrate), taken by the track loop.
  std::mutex trackRateMutex_; std::optional<std::pair<uint32_t, std::vector<std::pair<uint8_t, int>>>> trackRates_;
  std::array<std::optional<TrackRepair>,2> trackRepairs_{};
  std::optional<std::pair<uint32_t, std::vector<std::pair<uint8_t, int>>>> takeTrackRates() { std::lock_guard lock(trackRateMutex_); return std::exchange(trackRates_, std::nullopt); }
  // stream-size-v1 (stream_size.hpp): the client's latest decoder report (and
  // when it arrived), and what this session learned about load across resizes.
  std::atomic<uint64_t> clientDecoder_{0}, clientDecoderAt_{0};
  std::mutex scaleMemoryMutex_; std::string scaleMemorySession_; EncodeScaleMemory scaleMemory_;
  std::optional<ClientDecodeReport> clientDecodeReport() const {
    const auto packed = clientDecoder_.load();
    if (!packed || GetTickCount64() - clientDecoderAt_.load() > 3000) return {};
    return unpackDecoderReport(packed);
  }
  EncodeScaleMemory recallScale(const std::string& session) { std::lock_guard lock(scaleMemoryMutex_); return scaleMemorySession_ == session ? scaleMemory_ : EncodeScaleMemory{}; }
  void rememberScale(const std::string& session, const EncodeScaleMemory& memory) { std::lock_guard lock(scaleMemoryMutex_); scaleMemorySession_ = session; scaleMemory_ = memory; }
  // input-latency-v1 (input_latency.hpp): service stamps receipt, worker
  // reports injection and tags frames, service acknowledges at its send.
  InputLatencySession inputLatency_;
  // Set after every successful injection: an idle capture loop starts its next tick at once
  // instead of at the next fixed tick (a capture without a new-frame event). The frame-rate cap still applies.
  struct WakeEvent { HANDLE handle = CreateEventW(nullptr, FALSE, FALSE, nullptr); ~WakeEvent() { if (handle) CloseHandle(handle); } } inputWake_;
  // Every injected input: the capture loop starts a tick at once, and counts it (still_repaint.hpp).
  std::atomic<uint32_t> inputWakes_{0};
  void wakeCapture() { inputWakes_.fetch_add(1, std::memory_order_relaxed); if (inputWake_.handle) SetEvent(inputWake_.handle); }
  // The capture loop rests (still_repaint.hpp). What asks for a picture or ends the stream then wakes it, as an input
  // does; a loop that does not rest sees it at its next tick. Call it after the request is stored: the loop says that
  // it rests first and looks for a request then, so one of the two sees the other.
  std::atomic<bool> captureResting_{false};
  void endRest() { if (captureResting_) wakeCapture(); }
  bool pictureAsked() const { return keyFrameRequested_ || recoverRequested_ || streamStop_ || stopped_; }
  // cursor-v1 (cursor_channel.hpp): the capture owner leaves the cursor out of
  // the video of a granted session and describes it in kind-3 records. Shape
  // ids increase across the resize restarts of one session; the control thread
  // marks where each injected pointer event put the cursor.
  cursor::SessionShapeIds cursorIds_; cursor::InjectedPointer cursorInput_;
  // The service asked for the cursor again (AgentBridge::cursorResend); taken by the capture loop before its next key frame.
  std::atomic<bool> cursorResend_{false};
  // cursorArea_: the output the injected positions map onto; the capture
  // thread moves it when it follows an application's mode change.
  std::atomic<bool> cursorSeparated_{false}; std::mutex cursorAreaMutex_; RECT cursorArea_{};
  void cursorArea(RECT area){std::lock_guard lock(cursorAreaMutex_);cursorArea_=area;}
  void configureCursor(const Json& start,RECT area){cursorResend_=false;cursorSeparated_=cursor::sessionRequested(start);cursorArea(area);cursorInput_.reset();}
  // cursor-echo-v1 (cursor_channel.hpp): granted for the session; the client's
  // current request (0 none, else its number; kept across the stream restarts
  // of a resize of the same session like caret-v1, never into another
  // session); the event that wakes an idle poller when it changes.
  std::atomic<bool> cursorEchoGranted_{false}; std::atomic<uint32_t> cursorEchoRequest_{0},cursorEchoNumber_{0}; std::string cursorEchoSession_;
  WakeEvent cursorEchoWake_;
  void setCursorEcho(bool on){
    if(on){uint32_t number=cursorEchoNumber_.fetch_add(1)+1;if(!number)number=cursorEchoNumber_.fetch_add(1)+1;cursorEchoRequest_=number;}else cursorEchoRequest_=0;
    if(cursorEchoWake_.handle)SetEvent(cursorEchoWake_.handle);
  }
  void configureCursorEcho(const Json& start){
    cursorEchoGranted_=cursor::echoSessionRequested(start);if(bridge_)return;
    if(!cursorEchoGranted_||cursorEchoSession_!=sessionId_)setCursorEcho(false);
    cursorEchoSession_=cursorEchoGranted_?sessionId_:std::string();
    cursorCompose_.configure(cursor::composeSessionRequested(start),sessionId_);
  }
  // cursor-compose-v1: the same session rules; the capture reads it every tick.
  cursor::ComposeRequest cursorCompose_;
  void cursorEchoEnd(){setCursorEcho(false);cursorEchoSession_.clear();cursorCompose_.end();}
  // text-input-v1: only a session.start carrying the granted marker accepts
  // `text` input; any other session ignores it (and keeps keys).
  std::atomic<bool> textInput_{false};
  // touch-input-v1: likewise for `touch` frames (touch_input.hpp).
  std::atomic<bool> touchInput_{false};
  // pen-input-v1: likewise for `pen` frames (pen_input.hpp).
  std::atomic<bool> penInput_{false};
  // edge-grab-v1 (edge_grab.hpp): the client may ask for a line near a resting finger (edgeLook_, this Agent's last member).
  std::atomic<bool> edgeGrab_{false};
  edge::Env edgeEnv() {
    edge::Env env = edge::native::env();
    env.resting = [this](uint64_t token) { return input_.edgeResting(token); };
    env.hover = [this](uint64_t token, const std::vector<POINT>& moves, bool chromium) { return input_.edgeHover(token, moves, chromium); };
    env.back = [this](uint64_t token) { input_.edgeBack(token); };
    env.found = [this](uint64_t token, const edge::Line& line) { return input_.edgeFound(token, line); };
    env.answer = [this](const edge::Asked& asked, const edge::Line& line) { text(edge::answer(asked.session, asked.id, line, asked.area)); };
    return env;
  }
  uint32_t edgeTakes_ = 0;  // the dispatching thread
  void edgeWord(const Json& message, bool taken) {
    if (!edgeGrab_ || !touchInput_ || !systemButtons_.empty()) return;  // a button of the client's own mouse is down
    if (taken) { if (input_.edgeTake(message)) { ++edgeTakes_; wakeCapture(); } return; }
    auto asked = input_.edgeAsked(message);
    if (!asked) return;
    asked->session = sessionId_;
#ifdef MULTITAP_INPUT_LATENCY_TEST
    if (edgeGrabTestLook) { edgeGrabTestLook(*asked); return; }
#endif
    edgeLook_.ask(std::move(*asked));
  }
  // At the end of a stream whose client asked: what came of it, for the service's journal (edge::looksWord).
  void edgeEnd() noexcept {
    try { const auto counts = edgeLook_.takeCounts(); const auto takes = std::exchange(edgeTakes_, 0u); if (counts.asked && !sessionId_.empty()) text(edge::looksWord(sessionId_, counts, takes)); } catch (...) { }
  }
  // relative-mouse-v1: likewise for `moveRelative` (remote_pointer.hpp).
  std::atomic<bool> relativeMouse_{false};
  // caret-v1 (caret_follow.hpp): granted for the session, the client's current
  // watch request (kept across the stream restarts of a resize) and the user-
  // session tracker (worker only). stop() ends it before the queue goes away.
  std::atomic<bool> caretGranted_{false}, caretWanted_{false}; std::string caretSession_;
  CaretTracker caret_{[this](const std::string& message) { text(message); }};
  // Called after a successful injection: the hotspot position its normalized
  // coordinate maps to (the same mapping as planRemotePointerInput).
  void markCursorInput(const Json& message){
    if(!cursorSeparated_)return;
    const auto event=message.get("event").string();
    if(event!="move"&&event!="button"&&event!="wheel"&&event!="pen")return;
    const auto* x=std::get_if<double>(&message.get("x").value);const auto* y=std::get_if<double>(&message.get("y").value);
    if(!x||!y||!std::isfinite(*x)||!std::isfinite(*y)||*x<0||*x>1||*y<0||*y>1)return;
    RECT area{};{std::lock_guard lock(cursorAreaMutex_);area=cursorArea_;}const double width=double(area.right-area.left),height=double(area.bottom-area.top);if(width<2||height<2)return;
    cursorInput_.injected(POINT{LONG(std::lround(area.left+*x*(width-1))),LONG(std::lround(area.top+*y*(height-1)))},hostMonotonicUs());
  }
  Credentials credentials_; Status status_; AgentBridge* bridge_ = nullptr; AgentBridge::Send local_; std::atomic<bool> stopped_{true}, streamStop_{true}, active_{false}, closing_{false};
  BrokerConnectionStatus* brokerStatus_ = nullptr; std::atomic<uint64_t> brokerAttempt_{0};
  // boot-ready-v1: the service's timeline (tests substitute their own).
  BootTimeline* boot_ = &bootTimeline();
  // The first written report the broker shows as 연결 준비됨 (parsed only until then).
  void bootReady(const std::string& capabilities) noexcept { if(!boot_->reached(BootStage::ready))try{if(JsonParser::parse(capabilities).get("streaming").boolean())boot_->mark(BootStage::ready);}catch(...){ } }
  HostDiagnosticSchedule diagnosticSchedule_;
  std::function<HostUpdateEnvironment(const std::wstring&)> hostUpdateEnvironment_; std::unique_ptr<HostUpdater> updater_;
  std::function<HostPowerEnvironment()> hostPowerEnvironment_; std::unique_ptr<HostPower> power_; std::function<void()> machineChanged_;
  std::function<void(uint32_t,uint32_t)> captureDiagnostic_;
  LayoutKeeper layoutKeeper_;
  // The capture thread's way out when the stream is stopped before it has captured anything.
  struct CaptureStopped {};
  // audio_capture_control.hpp: one sound capture record (stage 47 of the worker's fixed record; 0 is none).
  void audioCaptureRecord(uint32_t value) noexcept { if(value&&captureDiagnostic_)try{captureDiagnostic_(audioCaptureRecordStage,value);}catch(...){ } }
  // speaker_mute.hpp: one speaker mute record (stage 49 of the worker's fixed record). The session object
  // does nothing (no thread, no audio object) until a stream's process-loopback capture starts.
  void speakerMuteRecord(uint32_t value) noexcept { if(value&&captureDiagnostic_)try{captureDiagnostic_(speakerMuteRecordStage,value);}catch(...){ } }
  // virtual-speaker-v1: what this worker knows of Windows' sound output. Its first word of a missing one also means that from then on it
  // has to say whose the output is. The mute asks that only where there can be a speaker of the Host's.
  SoundOutputs soundOutputs_;
  OutputWatch::Access soundOutputAccess(const std::string& session) {
    return {soundOutputNow, [this] { return soundOutputs_.whoseAsked(); },
            [this, session](const OutputLook& look) { if (look.now == Output::none) soundOutputs_.whose(); text(speakerOutputMessage(session, look)); },
            [this](std::optional<bool> there) { soundOutputs_.device(there); }, &soundOutputs_.seen()};
  }
  SpeakerMuteAccess speakerMuteAccess() {
    auto access = nativeSpeakerMuteAccess();
    access.own = [this, own = std::move(access.own)](const std::wstring& id) { return soundOutputs_.whoseAsked() && own(id); };
    return access;
  }
  SpeakerMuteSession speakerMute_{[this]{return speakerMuteAccess();},[this](uint32_t value){speakerMuteRecord(value);},speakerMuteLock};
  std::mutex speakerRecoveredMutex_; std::vector<uint32_t> speakerRecovered_;
  void speakerMuteFlush() noexcept { try{std::vector<uint32_t> values;{std::lock_guard lock(speakerRecoveredMutex_);values.swap(speakerRecovered_);}for(const auto value:values)speakerMuteRecord(value);}catch(...){ } }
  std::atomic<HINTERNET> socket_{nullptr}; std::thread worker_, capture_;
  // queueMutex_ guards the queue, queueClosed_, sending_ (the sender has
  // taken a packet and is writing it) and firstClose_ (the reason the first
  // close of the current channel gave, a literal; null before it).
  std::mutex queueMutex_; std::condition_variable queueCondition_; HostSendQueue queue_; bool queueClosed_ = true, sending_ = false; const char* firstClose_ = nullptr;
  // audio-stats-v1 (audio_stats.hpp): the worker's capture window, the service's send window.
  AudioCaptureWindow audioCapture_; AudioSendWindow audioSend_;
  // sound-over-size-v1: the single picture's sound. Its thread uses this Agent: stopStream() ends it, like the capture's.
  StreamSound sound_{[this](std::vector<uint8_t> packet) { enqueue({false, std::move(packet)}, true); }};
  // A video drop asks the encoder owner for an IDR (bridge, or this Agent's
  // own capture loop), at most every 500 ms; drops are recorded at most every 30 s
  // (the broker keeps only the newest eight Host events).
  // resourcesUptime_: the broker's ACK named host-resources-v2 (uptime in the heartbeat's resources).
  std::atomic<bool> keyFrameRequested_{false}, closingNegotiated_{false}, resourcesUptime_{false}, signinNegotiated_{false};
  // hostAction 291 (the capabilities acknowledgement) is written for a channel's first one and when its
  // answer changes (-1: none on this channel yet). Written for every one, a Host that announced on each
  // display probe (someone on it through Remote Desktop) wrote the row every ten seconds, and the rows the
  // server keeps for a Host, and the Host's own record, then held under an hour and a half.
  std::atomic<int> capabilityAckRecorded_{-1}; std::atomic<uint32_t> capabilityAckRecords_{0};
  void channelState(){capabilityAckRecorded_=-1;resume_.channel();}
  // udp-media-v1 LOSS for the capture loop: the oldest last-good PTS asked for, plus one (0: none).
  std::atomic<uint64_t> recoverRequested_{0};
  // tiles-keep-v1: with a LOSS, the first tile packet the client did not take (0: not known or none). The oldest waiting.
  std::atomic<uint32_t> tilesLostRequested_{0};
  std::atomic<bool> tilesHoldRequested_{false};  // tiles-hold-v1
  void requestTilesLost(uint32_t from) {
    uint32_t seen = tilesLostRequested_.load();
    while (from && (!seen || from < seen) && !tilesLostRequested_.compare_exchange_weak(seen, from)) {}
  }
  void requestRecover(uint64_t lastGood) {
    const uint64_t want = lastGood + 1; uint64_t seen = recoverRequested_.load();
    while ((!seen || want < seen) && !recoverRequested_.compare_exchange_weak(seen, want)) {}
  }
  StreamObservability observability_;
  std::atomic<uint64_t> observedWriteUs_{0};
  // Worker: the longest service pipe write since the capture loop's last report (capture_loop_stats.hpp).
  PipeWriteMax pipeWriteMax_;
  std::atomic<bool> observedWriteKnown_{false};
  std::mutex dropMutex_; Clock::time_point lastKeyFrameRequest_{}, lastDropRecord_{}, lastCloseRecord_{}; size_t droppedVideo_ = 0, droppedOther_ = 0; bool dropReported_ = false;
  std::string sessionId_; SessionStopBinding stopBinding_; RemoteInput input_; std::atomic<uint16_t> mediaEpoch_{0};
  std::atomic<std::shared_ptr<TrackSourceInput>> trackInput_;
  // Role::secure (worker only): the service's answer to this worker's helper
  // request, taken by the capture loop. worker.secure.ready carries two handles
  // the service duplicated into this process; they are owned from the moment the
  // message is read, so an answer nobody takes closes them. Input never passes
  // through here: the service routes it to the helper itself.
  std::mutex secureGrantMutex_; std::optional<secure::worker::Grant> secureGrant_; std::atomic<uint32_t> secureDenied_{0}, secureSeq_{0};
  // Independent outputs (secure_desktop_tracks.hpp): the same answers, one helper per output ("output": 0 or 1).
  std::array<std::optional<secure::worker::Grant>, secure::trackOutputs> trackSecureGrant_; std::array<std::atomic<uint32_t>, secure::trackOutputs> trackSecureDenied_{}, trackSecureSeq_{};
  void secureAnswer(const std::string& type, const Json& message, bool currentSession) {
    const auto output = secure::trackOutput(message);
    if (type == secure::controlFailed) { if (currentSession) if (const auto seq = secure::worker::controlSeq(message)) (output ? trackSecureDenied_[*output] : secureDenied_).store(*seq); return; }
    auto grant = secure::worker::adoptGrant(message);  // owned (and closed) even when it is not for this session
    if (!currentSession) return;
    std::lock_guard<std::mutex> lock(secureGrantMutex_);
    if (output) trackSecureGrant_[*output] = std::move(grant); else secureGrant_ = std::move(grant);
  }
  std::optional<secure::worker::Grant> trackSecureTakeGrant(size_t output) { std::lock_guard<std::mutex> lock(secureGrantMutex_); return output < secure::trackOutputs ? std::exchange(trackSecureGrant_[output], std::nullopt) : std::nullopt; }
  std::optional<secure::worker::Grant> secureTakeGrant() { std::lock_guard<std::mutex> lock(secureGrantMutex_); return std::exchange(secureGrant_, std::nullopt); }
  // hostAction 200 stage 246 (secure_desktop_scope.hpp): what a helper that ended counted of its input. Counts only.
  // "received" is written even when it is 0: no input reached the helper.
  void secureInputRecord(const secure::ipc::InputCounts& counts) noexcept {
    if (!captureDiagnostic_) return;
    const auto put = [&](uint32_t kind, uint32_t value, bool always = false) { if (value || always) try { captureDiagnostic_(secure::inputRecordStage, secure::input246(kind, value)); } catch (...) { } };
    put(secure::input246Received, counts.received, true); put(secure::input246Injected, counts.injected); put(secure::input246Dropped, counts.dropped);
    put(secure::input246Refused, counts.refused); put(secure::input246SendFailed, counts.sendFailed); if (counts.sendFailed) put(secure::input246LastError, counts.lastError);
  }
  // lock-stream-v1 (lock_stream.hpp), a marked stream only. lockBase_: the time base of this session's epoch, kept while
  // the stream goes from the desktop to the lock screen and back in it (its pictures go on counting from there), whether the epoch
  // was announced, and whether this session has shown the desktop: until then a stream that was opened while Windows is
  // locked sends no sound. lockShown_: this stream was started as its lock screen. lockReturning_: the capture of
  // the desktop has shown nothing since the last lock; it may begin again lockTries times. lockClock_: the session whose first
  // capture has looked for Windows' clock. All but lockShown_ (the worker's command loop) belong
  // to the capture thread; a new one starts after the last is joined.
  struct LockBase { std::string session; uint16_t epoch = 0; Clock::time_point began{}; bool announced = false, entered = false; };
  static constexpr unsigned lockTries = 6;
  LockLook lockLook_; LockBase lockBase_; std::string lockClock_; std::atomic<bool> lockShown_{false}, lockReturning_{false}, lockPreparing_{false}; std::atomic<unsigned> lockRetries_{0};
  // A marked stream's capture that cannot go on: true where the lock screen takes its place instead of the stream's end.
  bool lockGivesWay(const std::string& session, uint32_t stage, const std::string& what) {
    const bool locked = !lockLook_.unlocked();
    if (!locked && (!lockReturning_ || lockRetries_ >= lockTries)) return false;
    if (!locked) {
      const unsigned tries = ++lockRetries_;
      if (captureDiagnostic_) try { captureDiagnostic_(stage, streamCaptureFailureCode(what)); captureDiagnostic_(lockstream::recordStage, lockstream::record(lockstream::Record::retried, tries)); } catch (...) { }
    }
    streamStop_ = true; active_ = false; input_.reset();
    text(lockstream::workerMessage(lockstream::workerAway, session));
    return true;
  }
  // System input (system_input.hpp): for a stream whose worker cannot reach elevated windows the service writes
  // the client's input to its SYSTEM injector and marks the copy it hands this worker, which then injects nothing
  // itself and only keeps its bookkeeping (cursor mark, capture wake, latency sample). The marker comes from the
  // service's pipe only; the service removes a client's own field of that name. systemButtons_: the pointer
  // buttons such inputs hold (a drag, for the latency sample); control thread only.
  // systemInputNow_: the last input was such a one. reachWatch_ (input_reach.hpp) asks the service for that
  // injector when a window comes that this worker cannot reach. Fingers may still come to this worker while all else goes there
  // (ServiceSystemInput::attach): where the client has any, it says so whatever the last input was, and the service knows who has them.
  std::atomic<bool> systemInputNow_{false}; std::set<std::string> systemButtons_; inputreach::Watch reachWatch_;
  void watchReach(const std::string& session) {
    if (!local_ || bridge_ || !captureDiagnostic_ || session.empty()) return;
    const uint32_t own = secure::worker::processLevel(GetCurrentProcess());
    try { reachWatch_.start(own, [this] { return input_.aimed(); }, [this] { return systemInputNow_ && !touchInput_; }, [this, session, own](uint32_t window) { text(inputreach::askJson(session, own, window)); }); } catch (...) {}
  }
  // Independent outputs: the sequence number of an input the service asks this worker to place (its marker and
  // "systemSeq"). The answer is system_input_tracks.hpp's: ok and, for a positional event, the desktop pixel.
  std::optional<uint32_t> systemInputAsked(const Json& message) const {
    const auto* marker = std::get_if<bool>(&message.get(sysinput::workerMarker).value);
    const auto* seq = std::get_if<double>(&message.get(sysinput::workerSeq).value);
    if (!local_ || bridge_ || !marker || !*marker || !seq || !std::isfinite(*seq) || *seq < 1 || *seq > 2147483647.0 || std::floor(*seq) != *seq) return {};
    return uint32_t(*seq);
  }
  // The stream whose input the service may hand to its injector, for holdPointer (another thread).
  std::mutex inputSessionMutex_; std::string inputSession_;
  // The rectangle the stream's picture is on the desktop, for the injector's pointer positions. width, height: of a picture that shows it
  // with bars beside it, so that the service turns the client's places into that rectangle's own (ServiceSystemInput::onPicture).
  void systemInputArea(const std::string& session, const RECT& area, int width = 0, int height = 0) {
    if (!local_ || bridge_ || session.empty()) return;
    { std::lock_guard lock(inputSessionMutex_); inputSession_ = session; }
    try { text(std::string("{\"type\":\"") + sysinput::controlArea + "\",\"sessionId\":" + jsonQuote(session) + ",\"left\":" + std::to_string(area.left) + ",\"top\":" + std::to_string(area.top) + ",\"right\":" + std::to_string(area.right) + ",\"bottom\":" + std::to_string(area.bottom) + (width && height ? ",\"pictureWidth\":" + std::to_string(width) + ",\"pictureHeight\":" + std::to_string(height) : std::string()) + '}'); } catch (...) {}
  }
  // Lossless tiles are sent only for the session whose client opted in (ping
  // nonce prefix "lt1-") and did not pause them since ("lt0-": 게임 마우스
  // holds the mouse). Both survive the legacy resize restart of the same session.
  // losslessMoves_: that client also takes moves and rectangles ("lt1-m", tiles-v2).
  // losslessResync_: restarts that client asked for ("lt1-mr", tiles-resync-v1); a
  // stream starts its tile source again whenever it sees this count change.
  // losslessKeep_: that client takes a packet that names the one it follows ("lt1-mrk", tiles-keep-v1).
  // losslessAfter_: the last tile sequence a source of this session used; the next source of a
  // client that keeps counts on from it (lossless_tile_source.hpp, `after`).
  mutable std::mutex losslessMutex_; std::string losslessSession_; bool losslessOn_ = false, losslessMoves_ = false, losslessKeep_ = false; uint64_t losslessResync_ = 0; uint32_t losslessAfter_ = 0;
  bool losslessRequested(const std::string& session) const { std::lock_guard lock(losslessMutex_); return !session.empty() && session == losslessSession_ && losslessOn_; }
  bool losslessMoves(const std::string& session) const { std::lock_guard lock(losslessMutex_); return !session.empty() && session == losslessSession_ && losslessMoves_; }
  uint64_t losslessResync(const std::string& session) const { std::lock_guard lock(losslessMutex_); return !session.empty() && session == losslessSession_ ? losslessResync_ : 0; }
  bool losslessKeep(const std::string& session) const { std::lock_guard lock(losslessMutex_); return !session.empty() && session == losslessSession_ && losslessKeep_; }
  // What a new tile source of this session counts on from, and where one that ends leaves it.
  uint32_t losslessAfter(const std::string& session) const { std::lock_guard lock(losslessMutex_); return !session.empty() && session == losslessSession_ && losslessKeep_ ? losslessAfter_ : 0; }
  void losslessEnded(const std::string& session, uint32_t sequence) { std::lock_guard lock(losslessMutex_); if (!session.empty() && session == losslessSession_) losslessAfter_ = std::max(losslessAfter_, sequence); }
  void requestLossless(bool on = true, bool moves = false, bool resync = false, bool keep = false) {
    // Session0 answers pings itself; the worker owning the encoder needs the opt-in.
    if (bridge_) {
      std::string control = !on ? R"({"type":"stream.lossless","protocol":"tiles-v1","on":false)" : moves ? R"({"type":"stream.lossless","protocol":"tiles-v1","moves":true)" : R"({"type":"stream.lossless","protocol":"tiles-v1")";
      if (on && resync) control += R"(,"resync":true)";
      if (on && keep) control += R"(,"keep":true)";
      bridge_->control(JsonParser::parse(control + '}')); return;
    }
    {
      std::lock_guard lock(losslessMutex_);
      // A pause says nothing about moves; an opt-in says which entries the client takes.
      if (losslessSession_ != sessionId_) { losslessMoves_ = losslessKeep_ = false; losslessResync_ = 0; losslessAfter_ = 0; }
      losslessSession_ = sessionId_; losslessOn_ = on; if (on) { losslessMoves_ = moves; losslessKeep_ = keep; }
      if (!on || !resync) return;
      ++losslessResync_;
    }
    // rest-resync-v1: the client shows poisoned tiles until they start again, so a resting loop (still_repaint.hpp)
    // starts them now and not at its next tick (150 ms measured before, 40 ms now, as without a rest). After the
    // count is stored, as endRest() asks.
    endRest();
  }
#ifdef MULTITAP_TRACK_SOURCE_TEST
  TrackSourcePipeline::Monitors trackMonitors_;TrackSourcePipeline::CaptureFactory trackCapture_;std::optional<TrackDesktop> trackDesktop_;
 public:
  // Before localTrackStart: the desktop observations the pipeline reads (secure desktop tests).
  void trackTestDesktop(TrackDesktop desktop){trackDesktop_=std::move(desktop);}
 private:
#endif
  void report(const std::wstring& text) { if (status_) status_(text); }
  // udp-media-v1 (udp_probe_leg.hpp): the current stream's leg, in the service only.
  // Runs on the channel's receive thread, so it may neither wait nor throw: a throw
  // here would end the channel, and with it the stream.
  std::atomic<std::shared_ptr<UdpProbeLeg>> udpProbe_;
  std::atomic<std::shared_ptr<DirectInputDispatcher>> directInput_;
  uint64_t directSampleAt_=0;uint32_t directSampleCount_=0;
  void directInput(const DirectInputItem& item){
    if(stopped_||!bridge_)return;auto message=JsonParser::parse(item.body);
    if(message.get("type").string()=="input.fence")return;
    if(message.get("type").string()=="input"&&!std::holds_alternative<std::nullptr_t>(message.get("sample").value)){
      if(item.receivedUs>=directSampleAt_&&item.receivedUs-directSampleAt_>=1000000){directSampleAt_=item.receivedUs;directSampleCount_=0;}
      if(++directSampleCount_>20)if(auto* object=std::get_if<Json::Object>(&message.value))object->erase("sample");
    }
    if(const auto stamped=inputLatency_.stamp(message,item.receivedUs))bridge_->control(*stamped);else bridge_->control(message);
  }
  std::atomic<bool> routed_{false};  // this channel reached the Broker through host-route-v1
  HostResumeHold resume_;  // host-resume-v1: a stream kept through a lost channel (host_resume.hpp)
  // Restart recovery (broker_reconnect.hpp): the wait before the next dial, its
  // jitter, and when the broker last ended a stream as server_stopping (0: never).
  BrokerReconnectWait reconnectWait_; std::minstd_rand reconnectJitter_{std::random_device{}()}; std::atomic<uint64_t> brokerStoppingAt_{0};
  // run() only: the wait after a channel (or a dial) ended with this peer close status (0: none).
  // lost: the channel was up and its transport failed (channelLost).
  uint32_t channelEndWait(uint32_t remoteCloseCode,bool lost=false){const auto now=GetTickCount64();const bool restart=brokerRestartClose(remoteCloseCode,brokerStoppingAt_.exchange(0),now);return reconnectWait_.next(restart||lost,now,uint32_t(reconnectJitter_()),resume_.held());}
  // run() only, once per channel end: whether the channel that just ended was lost (hostChannelLost), from the reason
  // its first close gave (closeTransport, any thread) and run()'s own receive error and peer close status.
  bool channelLost(DWORD receiveError,uint32_t remoteCloseCode){const char* first=nullptr;{std::lock_guard lock(queueMutex_);first=std::exchange(firstClose_,nullptr);}return hostChannelLost(first?first:"",uint32_t(receiveError),remoteCloseCode);}
  // A channel ended: a granted stream outlives a lost (not refused) one for the
  // next channel; anything else stops it. A stopping service stops it right after.
  void channelEnded(const char* failure){if(auto input=directInput_.load())input->pause();if(!resume_.lost(bridge_&&active_&&!sessionId_.empty(),failure,GetTickCount64()))stopStream();else if(bridge_)bridge_->clipboardAway();}
  // The sender's write failed: the channel ends. A worker's stream (bridge_) is left to channelEnded, which keeps
  // a granted one. Clearing active_ here first made it look like no stream whenever a write was waiting when
  // the network went dark (field 12-06: two of three cuts during a session stopped the stream within a second;
  // the one kept had nothing waiting). The in-process capture still stops here.
  void sendFailed(DWORD error){{std::lock_guard lock(queueMutex_);sending_=false;}queueCondition_.notify_all();if(!bridge_){streamStop_=true;active_=false;}input_.reset();closeTransport("send_failed",error);}
  bool udpEligible_=false,udpRelativeAllowed_=false;  // auto bitrate, one output, no tracks: all else stays on the channel
  void udpGrant(const Json& message,size_t bytes) noexcept {
    try {
      auto grant=parseUdpGrant(message,bytes);if(!grant)return;
      udpProbeEnd();directSampleAt_=0;directSampleCount_=0;
      const auto input=grant->direct?std::make_shared<DirectInputDispatcher>([this](const DirectInputItem& item){directInput(item);}):nullptr;
      directInput_.store(input);
      auto leg=UdpProbeLeg::start(std::move(*grant),{[](uint32_t stage,uint32_t relay){recordHostEvent("hostAction",{{"action",udpProbeAction},{"stage",stage},{"error",relay},{"ok",stage==udpStageBound}});},udpResolveRelay,
        {[this]{bridge_->keyFrame();},[this](uint64_t rtt,uint32_t received,uint32_t lost,uint32_t arrivedBytes,uint32_t sentBytes,uint32_t lateUs){const int target=adaptive_.udpFeedback(rtt,received,lost,arrivedBytes,sentBytes,lateUs);if(const auto edge=adaptive_.takeEdge())recordPathEdge(*edge);if(const auto floor=adaptive_.takeFloor())recordPathFloor(*floor);if(const auto office=adaptive_.takeOffice())recordOfficeRate(*office);return target;},[this]{adaptive_.udpBacklog();},[this](bool onUdp){adaptive_.udpPath(onUdp);return adaptive_.target();},[this](uint64_t lastGood){bridge_->recover(lastGood);},[this,session=sessionId_](const std::string& address,uint16_t port){text("{\"type\":\"udp.local\",\"protocol\":\"udp-direct-v1\",\"sessionId\":"+jsonQuote(session)+",\"address\":"+jsonQuote(address)+",\"port\":"+std::to_string(port)+"}");},[this,session=sessionId_](const std::string& address,uint16_t port){text("{\"type\":\"udp.local\",\"protocol\":\"udp-direct-v1\",\"candidateType\":\"srflx\",\"sessionId\":"+jsonQuote(session)+",\"address\":"+jsonQuote(address)+",\"port\":"+std::to_string(port)+"}");},[input,relative=udpRelativeAllowed_](uint32_t sequence,uint16_t,const std::string& body){try{if(input&&validDirectInput(JsonParser::parse(body),relative))input->submit(false,{sequence,body,hostMonotonicUs()});}catch(...){}},[this](uint32_t from){bridge_->tilesLost(from);},[this]{return adaptive_.udpPace();},[this]{bridge_->holdTiles();}},
        [](uint32_t stage,uint32_t reason,uint32_t cause){recordHostEvent("hostAction",{{"action",udpPathAction},{"stage",stage},{"error",reason},{"cause",cause},{"ok",stage!=udpPathOnWss}});},recordCardGap});
      if(auto old=udpProbe_.exchange(std::move(leg)))old->close();
    } catch (...) { }
  }
  void udpKey(const Json& message) noexcept {
    try {
      const auto leg=udpProbe_.load();if(!leg||!udpEligible_||message.get("sessionId").string()!=sessionId_)return;
      if(const auto reply=leg->exchange(message,sessionId_,adaptive_.target()))text(*reply);
    } catch (...) { }
  }
  void udpProbeEnd() noexcept {if(auto leg=udpProbe_.exchange({}))leg->close();if(auto input=directInput_.exchange({}))input->stop();}
  // Ends the broker channel. The close of an established service channel is
  // recorded with its fixed reason and Win32 error (hostAction 241) so the
  // broker's Host diagnostics say why after the reconnect.
  void closeTransport(const char* reason="transport_closed",DWORD error=0,uint32_t remoteCode=0) {
    // The status pipe keeps its released vocabulary.
    if(brokerStatus_&&!stopped_)brokerStatus_->disconnected(brokerAttempt_.load(),std::string_view(reason)=="send_queue_stalled"?"send_failed":reason);
    const auto socket=socket_.exchange(nullptr);signinNegotiated_=false;
    if(socket){if(bridge_)try{bridge_->mainDisconnected(socket);}catch(...){}WinHttpCloseHandle(socket);if(brokerStatus_&&!stopped_&&!closing_)recordChannelClose(reason,error,remoteCode);}
    // The first close of an open channel names why it ended (restart recovery, channelLost).
    { std::lock_guard lock(queueMutex_); if (!queueClosed_) firstClose_ = reason; queueClosed_ = true; queue_.clear(); }
    queueCondition_.notify_all();
  }
  void recordChannelClose(const char* reason,DWORD error,uint32_t remoteCode){
    { std::lock_guard lock(dropMutex_); const auto now=Clock::now(); if(lastCloseRecord_!=Clock::time_point{}&&now-lastCloseRecord_<std::chrono::seconds(10))return; lastCloseRecord_=now; }
    if(remoteCode>=1000&&remoteCode<=4999)recordHostEvent("hostAction",{{"action",241},{"stage",hostChannelCloseCode(reason)},{"error",int64_t(error)},{"cause",int64_t(remoteCode)},{"ok",false}});
    else recordHostEvent("hostAction",{{"action",241},{"stage",hostChannelCloseCode(reason)},{"error",int64_t(error)},{"ok",false}});
  }
  // host-closing-v1: a deliberate close first tells a broker that accepts it,
  // so its sessions end with this reason. Queued media is dropped (the stream
  // ends anyway); waits at most 300 ms for the sender to write the notice.
  void closingNotice(const char* reason){if(closingNegotiated_&&socket_.load())queueClosingNotice(reason,true);}
  void queueClosingNotice(const char* reason,bool wait){
    const std::string message=std::string("{\"type\":\"host.closing\",\"reason\":")+jsonQuote(reason)+'}';
    std::unique_lock lock(queueMutex_);if(queueClosed_)return;
    queue_.dropMedia();if(!queue_.admit({true,{message.begin(),message.end()},false,Clock::now()},0).queued)return;
    queueCondition_.notify_all();
    if(wait)queueCondition_.wait_for(lock,std::chrono::milliseconds(300),[this]{return queueClosed_||(queue_.empty()&&!sending_);});
  }
  bool admitMainText(HINTERNET expected,const std::string& value){
    if(!expected||value.empty()||value.size()>65536)return false;
    std::lock_guard lock(queueMutex_);
    if(stopped_||socket_.load()!=expected||queueClosed_)return false;
    const auto admitted=queue_.admit({true,{value.begin(),value.end()},false,Clock::now()},0);
    if(!admitted.queued)return false;queueCondition_.notify_all();return true;
  }
  // late-answer-v1: an IME answer comes later, from the bridge's IME thread, and that thread outlives this Agent: at a
  // service stop or reload the service lets go of the Agent first and stops the IME thread last. The answer used to
  // capture the Agent itself and called enqueue on freed memory. It now goes through this slot, which the Agent
  // empties before anything of it goes (an answer on its way is waited for; enqueue never blocks for long).
  struct LateSend{explicit LateSend(Agent* owner):agent(owner){}std::mutex mutex;Agent* agent;};
  std::shared_ptr<LateSend> lateSend_=std::make_shared<LateSend>(this);
  // `stamped`: the packet has its epoch already (stream_sound.hpp: sound of the epoch the client still has).
  void enqueue(Outgoing packet, bool stamped = false) {
    if (bridge_ || packet.text || stamped) { enqueueNow(std::move(packet)); return; }
    const auto epoch = mediaEpoch_.load(); stampMediaEpoch(packet.bytes, epoch);
    const bool key = packet.bytes.size() >= 12 && packet.bytes[0] == 1 && (packet.bytes[1] & 1);
    enqueueNow(std::move(packet)); if (key) sound_.keyFrame(epoch);
  }
  void enqueueNow(Outgoing packet) {
    if (local_) { const auto began=Clock::now(); if(!bridge_&&!packet.capabilities)local_(packet.text,std::move(packet.bytes));else (void)publishOutgoing(packet,[this](bool text,const std::vector<uint8_t>& bytes){local_(text,bytes);return true;}); if(!bridge_)pipeWriteMax_.observe(Clock::now()-began); return; }
    // An adaptive session observes what enters the send queue and its depth.
    const bool adaptive = adaptive_.active();
    // The worker's mark on video that answers a LOSS (mediaPacket) is for the UDP leg only.
    bool recovery = false;
    if (!packet.text && packet.bytes.size() > 1 && packet.bytes[0] == 1 && (packet.bytes[1] & 2)) { recovery = true; packet.bytes[1] &= uint8_t(~2); }
    if (adaptive) { if (packet.text) adaptive_.annotate(packet.bytes); adaptive_.outgoing(packet.text, packet.bytes); }
    relayDid(RelayStep::sendRate);
    if (bridge_) { const auto leg = udpProbe_.load(); const bool taken = leg && leg->outgoing(packet.text, packet.bytes, recovery); relayDid(RelayStep::sendUdp); if (taken) return; }
    packet.queuedAt = Clock::now();
    SendQueueAdmission admission; uint64_t oldestUs = 0; size_t depthBytes = 0, depthPackets = 0;
    { std::lock_guard lock(queueMutex_); if (queueClosed_) return;
      // A media backlog drops video until the next IDR (send_queue.hpp); it
      // used to close this whole channel and with it every session of the Host.
      admission = queue_.admit(std::move(packet), adaptive ? adaptiveHostQueuePackets : 32);
      if (admission.queued) { oldestUs = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - queue_.oldest()).count()); depthBytes = queue_.bytes(); depthPackets = queue_.packets(); } }
    relayDid(RelayStep::sendQueue);
    if (admission.stalled) { report(L"서버 전송이 멈췄습니다 · 연결을 다시 설정합니다."); closeTransport("send_queue_stalled"); return; }
    if (admission.droppedVideo || admission.droppedOther) mediaDropped(admission);
    if (admission.droppedAudio) audioSend_.dropped(admission.droppedAudio);
    if (admission.requestKeyFrame) requestKeyFrame();
    if (admission.queued) { queueCondition_.notify_one(); if (adaptive) adaptive_.queue(oldestUs, depthBytes, depthPackets); }
  }
  // hostAction 240: media the send queue skipped (stage 1: video, the stream
  // waits for an IDR; stage 2: audio/tiles only), counted per record.
  void mediaDropped(const SendQueueAdmission& admission) {
    bool first = false, record = false; size_t video = 0, other = 0;
    { std::lock_guard lock(dropMutex_); droppedVideo_ += admission.droppedVideo; droppedOther_ += admission.droppedOther;
      const auto now = Clock::now(); first = !std::exchange(dropReported_, true);
      if (lastDropRecord_ == Clock::time_point{} || now - lastDropRecord_ >= std::chrono::seconds(30)) { record = true; lastDropRecord_ = now; video = std::exchange(droppedVideo_, 0); other = std::exchange(droppedOther_, 0); } }
    if (first) report(L"서버 전송이 밀려 영상 프레임을 건너뜁니다.");
    if (record) recordHostEvent("hostAction", {{"action", 240}, {"stage", video ? 1 : 2}, {"dropped", int64_t(std::min<size_t>(video + other, 4294967295u))}});
  }
  void requestKeyFrame() {
    { std::lock_guard lock(dropMutex_); const auto now = Clock::now(); if (lastKeyFrameRequest_ != Clock::time_point{} && now - lastKeyFrameRequest_ < std::chrono::milliseconds(500)) return; lastKeyFrameRequest_ = now; }
    if (bridge_) bridge_->keyFrame(); else keyFrameRequested_ = true;
  }
  void text(const std::string& message) { enqueue({true, {message.begin(), message.end()}}); }
  std::string observedWorkerStats(const std::string& raw,std::optional<std::pair<uint64_t,uint64_t>> readback={}) noexcept {
    return observability_.augment<Json>(raw,false,{},readback,JsonParser::parse,streamObservationJson);
  }
  ObservedSendQueue observedQueue() {
    ObservedSendQueue snapshot;
    {std::lock_guard lock(queueMutex_);snapshot.packets=queue_.packets();snapshot.bytes=queue_.bytes();
      if(!queue_.empty())snapshot.oldestUs=uint64_t(std::max<int64_t>(0,std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-queue_.oldest()).count()));}
    if(observedWriteKnown_)snapshot.writeUs=observedWriteUs_.load();
    return snapshot;
  }
  template<class Sink> bool publishOutgoing(const Outgoing& packet,Sink&& sink){
    // Build readiness on the sole sending thread, never when an announcement
    // is queued. Otherwise a slow old producer can overwrite a newer profile.
    // Verified initial/resize metadata must follow its fresh capabilities on
    // the SAME channel, before the client can receive the first new IDR.
    const auto type=bridge_&&packet.text&&!packet.capabilities?JsonParser::parse(std::string(packet.bytes.begin(),packet.bytes.end())):Json{};
    // A result with its own capability report (host.display.result) is newer
    // than the heartbeat's: the next heartbeat reads a fresh one.
    if(std::holds_alternative<Json::Object>(type.get("capabilities").value))heartbeatCapabilities_={};
    // input-latency-v1: the worker's private injection report becomes the
    // public acknowledgement here, at the actual write, so its hold time also
    // covers this send queue. Reports/tags of an unnegotiated or retired
    // session are never written: a released broker would reject the channel.
    if(type.get("type").string()=="worker.input.latency"||type.get("type").string()=="input.frame"){
      const auto value=type.get("type").string()=="input.frame"?inputLatency_.frame(type,hostMonotonicUs()):inputLatency_.acknowledge(type,hostMonotonicUs());
      if(!value)return true;
      // The tag's video packet follows: its write is timed against the
      // worker's encoder output (the private field is not in `value`).
      if(type.get("type").string()=="input.frame")inputLatency_.expectVideo(type,hostMonotonicUs());
      const std::vector<uint8_t> bytes(value->begin(),value->end());
      return sink(true,bytes);
    }
    const bool metadata=type.get("type").string()=="stream.info";
    if(packet.capabilities||metadata){
      if(!bridge_)return false;
      bool idleLeasePending=false;
      const auto capabilities=bridge_->capabilitiesForSend(idleLeasePending);
      const auto message="{\"type\":\"host.capabilities\",\"capabilities\":"+capabilities+'}';
      const std::vector<uint8_t> bytes(message.begin(),message.end());
      if(!sink(true,bytes))return false;
      heartbeatCapabilities_={capabilities,Clock::now(),idleLeasePending};
      bootReady(capabilities);
      if(packet.capabilities)return true;
    }
    // input-latency-v1 sessions: the statistics written now carry this send
    // path's share for recently tagged packets (observational member).
    if(bridge_&&type.get("type").string()=="stream.stats"&&packet.bytes.size()>1&&packet.bytes.back()=='}'){
      // audio-stats-v1: this window's audio on WebSocket and on the UDP path.
      if(const auto leg=udpProbe_.load()){const auto [sent,dropped]=leg->takeAudio();if(sent)audioSend_.sent(sent);if(dropped)audioSend_.dropped(dropped);}
      const auto extra=inputLatency_.sendTimingJson(hostMonotonicUs())+audioSend_.takeJson();
      if(!extra.empty()||observability_.enabled()){
        auto raw=std::string(packet.bytes.begin(),packet.bytes.end());raw.insert(raw.size()-1,extra);
        if(observability_.enabled()){raw=observability_.augment<Json>(raw,true,observedQueue(),{},JsonParser::parse,streamObservationJson);queueHostObservationLog(raw);}
        return sink(true,std::vector<uint8_t>(raw.begin(),raw.end()));
      }
    }
    if(bridge_&&!packet.text&&packet.bytes.size()>=12&&packet.bytes[0]==1){
      uint64_t pts=0;for(int n=0;n<8;++n)pts|=uint64_t(packet.bytes[4+n])<<(8*n);
      const auto started=hostMonotonicUs();const bool written=sink(false,packet.bytes);
      if(written){const auto finished=hostMonotonicUs();inputLatency_.videoWritten(pts,started,finished);if(observability_.enabled()){observedWriteUs_=finished-started;observedWriteKnown_=true;}}
      return written;
    }
    // audio-stats-v1: an audio packet's wait in the send queue (queued -> its write starts).
    const bool audio=bridge_&&!packet.text&&packet.bytes.size()>12&&packet.bytes[0]==2&&packet.queuedAt!=Clock::time_point{};
    const uint64_t waited=audio?uint64_t(std::max<int64_t>(0,std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-packet.queuedAt).count())):0;
    if(bridge_&&!packet.text&&observability_.enabled()){
      const auto began=Clock::now();const bool written=sink(false,packet.bytes);
      if(written){observedWriteUs_=uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-began).count());observedWriteKnown_=true;}
      if(written&&audio)audioSend_.written(waited);
      return written;
    }
    const bool written=sink(packet.text,packet.bytes);
    if(written&&audio)audioSend_.written(waited);
    return written;
  }
  // Worker only: caret-v1 for this start. The watch request survives a restart
  // of the same session (resize); any other session starts unwatched.
  void configureCaret(const Json& start,const RECT& source){
    caretGranted_=caretSessionRequested(start);if(bridge_)return;
    const bool same=caretGranted_&&caretSession_==sessionId_;
    if(!same){caret_.watch(false);caretWanted_=false;}
    caretSession_=caretGranted_?sessionId_:std::string();
    if(caretGranted_){caret_.configure(sessionId_,source);if(caretWanted_)caret_.watch(true);}
  }
  void caretEnd(){caret_.watch(false);caretWanted_=false;caretSession_.clear();}
  // background-video-v1 (background_video.hpp): granted per session.start; the client's latest request survives a
  // restart of the same session (a resize), any other session starts shown.
  std::atomic<bool> backgroundGranted_{false}, streamBackground_{false}; std::string backgroundSession_;
  void configureBackground(const Json& start){
    const bool granted=backgroundVideoGranted(start);
    if(!granted||backgroundSession_!=sessionId_)streamBackground_=false;
    backgroundGranted_=granted;backgroundSession_=granted?sessionId_:std::string();
  }
  void backgroundEnd(){streamBackground_=false;backgroundGranted_=false;backgroundSession_.clear();}
  // keepSound: the sound that was kept for this session's next stream goes on (stream_sound.hpp).
  void stopStream(bool stopBridge=true, bool keepSound=false) {
    resume_.clear();udpProbeEnd();active_ = false; streamStop_ = true;if(!keepSound)sound_.hush();lockShown_=false;reachWatch_.stop();endRest();if(auto input=trackInput_.exchange({}))input->close();input_.reset();adaptive_.stop();inputLatency_.stop();observability_.reset();observedWriteKnown_=false;cursorSeparated_=false;cursorInput_.reset();
    if (bridge_&&stopBridge) bridge_->stop();
    if (capture_.joinable()) capture_.join();
    if (!keepSound) sound_.stop();
    finishHostObservationLog(sessionId_);
    { std::lock_guard lock(queueMutex_); queue_.clear(); }
    { std::lock_guard lock(dropMutex_); dropReported_ = false; droppedVideo_ = droppedOther_ = 0; }
    audioSend_.clear();
    keyFrameRequested_ = false; recoverRequested_ = 0; tilesLostRequested_ = 0; tilesHoldRequested_ = false;
    sessionId_.clear();
  }
  // The session worker's start. What startStream throws before its capture thread runs (the checks of the
  // command and of the monitors as Windows lists them at that instant) is a failed start like one its capture
  // thread finds a line later: recorded (stage streamStartCheckStage) and told to the client, and the worker goes
  // on to be stopped in order. Left to its caller, the exception ended the worker's command loop with exit code 0,
  // no record and no word to anyone. A session ID that cannot be named in a notice is still the caller's.
  // show: what a marked stream shows in place of its capture (lock-stream-v1).
  void stream(const Json& control, lockstream::Show show = lockstream::Show::desktop) {
    if (bridge_ || !local_) { startStream(control); return; }
    try { startStream(control, show); }
    catch (const std::exception& error) { if (!startFailed(control, error.what(), show)) throw; }
    catch (...) { if (!startFailed(control, "", show)) throw; }
  }
  bool startFailed(const Json& control, const std::string& what, lockstream::Show show = lockstream::Show::desktop) noexcept {
    try {
      const auto session = control.get("sessionId").string();
      if (session.empty() || session.size() > 80 || session.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::string::npos) return false;
      streamStop_ = true; active_ = false; input_.reset(); sound_.stop();
      // lock-stream-v1: Windows locked before the capture thread ran, or its desktop is not all there after an unlock.
      if (show != lockstream::Show::lockScreen && lockstream::requested(control) && lockGivesWay(session, streamStartCheckStage, what)) return true;
      try { if (captureDiagnostic_) captureDiagnostic_(streamStartCheckStage, streamCaptureFailureCode(what)); } catch (...) { }
      report(L"화면 전송 시작 실패: " + wide(what));
      const auto epoch = control.get("epoch").number(0);
      const bool resized = control.get("resizeProtocol").string() == "epoch-v1" && !control.get("resizeId").string().empty() && epoch >= 0 && epoch <= 65535 && std::floor(epoch) == epoch;
      const std::string epochFields = resized ? ",\"sessionId\":" + jsonQuote(session) + ",\"epoch\":" + std::to_string(uint16_t(epoch)) + ",\"requestId\":" + jsonQuote(control.get("requestId").string()) + ",\"resizeId\":" + jsonQuote(control.get("resizeId").string()) : std::string();
      const char* reason = interactiveDesktopAvailable() ? streamCapturePublicFailure(what, "capture_failed", streamSizeV2(control)) : "no_interactive_session";
      text(captureFailureNotice(resized, false, epochFields, session, reason));
      return true;
    } catch (...) { return false; }
  }
  // lock-stream-v1: the stream while Windows is locked. The same picture size, encoder settings, epoch and time base as
  // the capture of the desktop, whose place it has in the capture thread; no tiles, no statistics, no end in time. What it
  // shows comes from the service's helper (LockFeed), and the client's input goes there without passing here. It says
  // when the desktop is back (worker.lock.back) and keeps the last picture until it is stopped for that.
  // asItIs: the same loop over the desktop (desktopAsItIs), which it draws itself until Windows is locked again.
  struct LockView { const std::string& session; const std::string& epochFields; const std::string& scale; RECT source; int width, height, fps, bitrate, floorBitrate; const AdaptiveBitrateRequest& rate; bool cursorSeparated, asItIs, pc; Clock::time_point beginning; };
  void lockLoop(const LockView& view, const std::function<std::string()>& audioInfo, const std::function<void()>& audioGo, const char*& failureReason, uint32_t& captureStage, bool& announced) {
    if (view.asItIs) lockBase_.entered = true; else lockReturning_ = true;
    const auto asked = Clock::now();
    const int width = view.width, height = view.height;
    const auto ms = [](Clock::duration value) { return uint64_t(std::max<int64_t>(0, std::chrono::duration_cast<std::chrono::milliseconds>(value).count())); };
    const auto pts = [&view] { return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - view.beginning).count()); };
    const auto record = [this](uint32_t value) { if (captureDiagnostic_) try { captureDiagnostic_(lockstream::recordStage, value); } catch (...) { } };
    // media_warmup.hpp: the device of the capture before, and then of the one after.
    const auto device = captureDevices_.take();
    struct Keep { CaptureDevices& devices; const std::shared_ptr<ID3D11Device>& device; ~Keep() { try { if (device) devices.keep(device); } catch (...) { } } } keep{captureDevices_, device};
    captureStage = 4; failureReason = "encoder_failed";
    captureDevices_.awaitEncoder();
    int applied = view.bitrate;
    Encoder encoder(width, height, view.fps, applied, EncoderTuning{}, EncoderBackend::automatic, device ? captureDeviceGpuAdapter(device.get()) : std::nullopt, device.get());
    try {
      encoder.setOutputObserver([this, session = view.session](const EncoderOutputObservation& output) { const auto packet = encoderUsagePacket({session, 0, {"0", mediaEpoch_.load(), encoderDiagnostic(output.backend, output.hardware, output.softwareFallbackCode)}}); if (!packet.empty()) text(packet); });
      encoder.setGpuRetryObserver([this](uint32_t kind, uint32_t attempt, uint32_t code) { try { if (captureDiagnostic_) captureDiagnostic_(45, gpuRetryRecordValue(kind, attempt, code)); } catch (...) { } });
    } catch (...) { }
    FrameEncodePolicy policy(size_t(width) * height * 3 / 2, FrameRefinement::forCbr(applied, view.fps));
    // cursor-v1: the pointer is in these pictures, so the client is told to draw none of its own.
    std::optional<cursor::SharedChannel> cursorChannel;
    if (view.cursorSeparated) cursorChannel.emplace(view.source, cursor::Channel::Allocate([this, &view] { return cursorIds_.next(view.session); }));
    // Said with the first picture: until then the client keeps the one it has.
    const auto announce = [&] {
      captureStage = 5;
      const auto sound = audioInfo(); if (lockBase_.entered) audioGo();
      text("{\"type\":\"stream.info\",\"codec\":\"h264\",\"width\":" + std::to_string(width) + ",\"height\":" + std::to_string(height) + ",\"sourceWidth\":" + std::to_string(view.source.right - view.source.left) + ",\"sourceHeight\":" + std::to_string(view.source.bottom - view.source.top) +
        ",\"captureBackend\":\"gdi\",\"fpsTarget\":" + std::to_string(view.fps) + ",\"bitrate\":" + std::to_string(applied) + (view.rate.adaptive ? ",\"bitrateMode\":\"auto\",\"bitrateMax\":" + std::to_string(view.rate.maximum) : std::string()) + ",\"audio\":" + sound + view.scale + view.epochFields + '}');
      announced = lockBase_.announced = true;
    };
    bool answerLoss = false, said = false;
    const auto emit = [&](Frame frame) {
      if (!policy.output(frame.ptsUs, frame.key, pts(), frame.bytes.size())) throw std::runtime_error("Encoder output timestamp did not match a submitted frame");
      const bool key = frame.key;
      enqueue({false, mediaPacket(1, frame.ptsUs, frame.bytes, key, std::exchange(answerLoss, false))});
      if (key && cursorChannel) cursorChannel->keyFrame();
    };
    const auto show = [&](const std::vector<uint8_t>& nv12) {
      if (!std::exchange(said, true)) announce();
      captureStage = 8;
      if (view.rate.adaptive) if (const int wanted = requestedBitrate_.exchange(0)) {
        const int value = std::clamp(wanted, view.floorBitrate, view.rate.maximum);
        if (value != applied && encoder.setBitrate(value)) { applied = value; autoBitrate_ = value; policy.retarget(FrameRefinement::forCbr(value, view.fps)); }
      }
      if (cursorResend_.exchange(false) && cursorChannel) cursorChannel->pictureRestart();
      const bool keyFrame = keyFrameRequested_.exchange(false); if (keyFrame) encoder.requestKeyFrame();
      if (const uint64_t lost = recoverRequested_.exchange(0)) { answerLoss = true; if (!keyFrame && !encoder.recover(lost - 1)) encoder.requestKeyFrame(); }
      const uint64_t at = pts();
      if (policy.prepare(nv12, at, keyFrame || answerLoss).submit) encoder.encode(EncoderPicture{nv12.data(), nullptr, {}}, at, emit);
      if (cursorChannel) try { cursorChannel->hide(hostMonotonicUs(), [&](const std::vector<uint8_t>& record) { enqueue({false, mediaPacket(cursor::mediaKind, at, record)}); }); } catch (...) { }
    };
    lockstream::LockFeed feed(secureSeq_.load(), asked);
    // A capture that could not begin after the unlock is given a little longer each time.
    lockstream::DesktopBack back(asked + std::chrono::milliseconds(500) * lockRetries_.load());
    std::shared_ptr<secure::worker::Mapping> mapping; std::optional<secure::ipc::InputCounts> counts;
    // prompt: the helper asked for last is that of a UAC prompt, which came up as Windows was unlocked and stands there
    // for a second. It is the ordinary one (secure_desktop_switch.hpp), with its own rule at the service.
    bool held = false, prompt = false;
    const auto send = [&](std::string packet) { if (!prompt) { packet.pop_back(); packet += std::string(",\"purpose\":\"") + lockstream::purpose + "\"}"; } try { text(packet); } catch (...) { } };
    const auto drop = [&] { if (counts) { secureInputRecord(*counts); counts.reset(); } mapping.reset(); if (std::exchange(held, false)) send(secure::worker::controlJson(secure::controlStop, view.session)); };
    const auto finish = [&] { drop(); (void)secureTakeGrant(); secureDenied_ = 0; secureSeq_.store(feed.number()); };
    struct Finish { const decltype(finish)& run; ~Finish() { try { run(); } catch (...) { } } } finishing{finish};
    std::vector<uint8_t> lockNv12, noticeNv12, scaled, drawn; int noticeShown = -1;
    const size_t nvBytes = size_t(width) * height * 3 / 2;
    bool unlocked = false, desktop = false, returned = false, owned = false; Clock::time_point looked{}, drew{}, keyed{}; RECT placed{}; std::optional<Clock::time_point> away;
    while (!streamStop_ && !stopped_) {
      const auto now = Clock::now();
      if (looked == Clock::time_point{} || now - looked >= std::chrono::milliseconds(50)) {
        looked = now; unlocked = lockLook_.unlocked(); desktop = lockLook_.desktop();
        // As it is, until it is locked again: then the lock screen takes this loop's place (failed()).
        if (view.asItIs && !unlocked) throw std::runtime_error(secureDesktopUnavailable);
        if (!view.asItIs && back.look(unlocked, desktop, now)) { if (!std::exchange(returned, true)) record(lockstream::record(lockstream::Record::desktop, ms(now - asked))); text(lockstream::workerMessage(lockstream::workerBack, view.session)); }
        if (!unlocked || desktop) away.reset(); else if (!away) away = now;
      }
      captureStage = 6;
      const bool own = view.asItIs && desktop;
      if (own != std::exchange(owned, own)) keyFrameRequested_ = true;
      if (view.asItIs && lockPreparing_ && now - keyed >= std::chrono::seconds(1)) { keyed = now; keyFrameRequested_ = true; }
      if (own && now - drew >= std::chrono::milliseconds(33)) {
        drew = now;
        RECT display{};
        if (lockLook_.picture && lockLook_.picture(drawn, width, height, display) && drawn.size() == size_t(width) * height * 4) {
          lockNv12.resize(nvBytes); bgraToNv12(drawn.data(), lockNv12.data(), width, height);
          if (!EqualRect(&display, &placed)) {
            placed = display;
            const auto area = lockstream::around({display.left, display.top, display.right, display.bottom}, width, height);
            input_.area(display, RECT{area.left, area.top, area.right, area.bottom}); systemInputArea(view.session, display, width, height);
          }
          lockReturning_ = false; lockRetries_ = 0;
        }
      }
      if (auto grant = secureTakeGrant()) {
        const uint32_t seq = grant->seq;
        if (auto mapped = secure::worker::mapGrant(std::move(*grant))) { feed.attach(std::shared_ptr<const uint8_t>(mapped, mapped->view), mapped->width, mapped->height, seq, now); if (feed.attached()) mapping = std::move(mapped); }
        else feed.denied(seq, now);
      }
      if (const uint32_t denied = secureDenied_.exchange(0)) feed.denied(denied, now);
      // Nothing to ask the service for while this loop draws the desktop, except how a prompt's helper ended.
      const auto tick = own && !feed.attached() ? lockstream::LockFeed::Tick{} : feed.tick(now, !unlocked || (away && now - *away >= std::chrono::seconds(1)));
      for (unsigned i = 0; i < tick.recordCount; ++i) record(tick.records[i]);
      if (feed.attached()) counts = feed.inputs();
      if (tick.drop) drop();
      if (tick.request) {
        prompt = unlocked; held = true;
        if (!prompt) send(secure::worker::requestJson(view.session, tick.request, {0, 0, uint32_t(width), uint32_t(height), 0, 0}));
        else if (const auto output = secure::worker::ownedOutputForRect(view.asItIs ? placed : view.source)) send(secure::worker::requestJson(view.session, tick.request, *output));
        else { held = false; feed.denied(tick.request, now); }
      }
      if (tick.first) send(secure::worker::controlJson(secure::controlActive, view.session));
      if (tick.turned) keyFrameRequested_ = true;
      if (own) { if (!lockNv12.empty()) show(lockNv12); }
      else if (tick.notice) {
        // Unlocked, and no prompt: the desktop comes in a moment, and until then there is nothing to tell.
        if (const int which = !unlocked ? 0 : desktop ? 1 : 2; which != std::exchange(noticeShown, which)) {
          noticeNv12.assign(nvBytes, 0);
          if (which == 1) { std::fill_n(noticeNv12.begin(), size_t(width) * height, uint8_t(16)); std::fill(noticeNv12.begin() + size_t(width) * height, noticeNv12.end(), uint8_t(128)); }
          else { const auto bgra = which == 2 ? secureDesktopNoticePicture(width, height, ui_text::Id::SecureNoticeTitle, secureNoticeLines(view.pc)) : secureDesktopNoticePicture(width, height, ui_text::Id::LockNoticeTitle, lockNoticeLines(view.pc)); bgraToNv12(bgra.data(), noticeNv12.data(), width, height); }
        }
        show(noticeNv12);
      } else if (feed.has()) {
        if (tick.fresh || lockNv12.empty()) {
          const auto& bgra = feed.frame(); const uint32_t from = feed.width(), rows = feed.height();
          const uint8_t* picture = bgra.data();
          if (bgra.size() != size_t(from) * rows * 4) throw std::runtime_error("secure_frame_size");
          if (from != uint32_t(width) || rows != uint32_t(height)) { scaled.resize(size_t(width) * height * 4); secure::scaleBgra(picture, from, rows, scaled.data(), uint32_t(width), uint32_t(height)); picture = scaled.data(); }
          lockNv12.resize(nvBytes); bgraToNv12(picture, lockNv12.data(), width, height);
        }
        show(lockNv12);
      }
      if (mapping && mapping->event.value && !tick.notice) WaitForSingleObject(mapping->event.value, 16);
      else std::this_thread::sleep_for(std::chrono::milliseconds(tick.notice ? 50 : 10));
    }
  }
  void startStream(const Json& control, lockstream::Show show = lockstream::Show::desktop) {
    const auto startBegan = std::chrono::steady_clock::now();
    stopStream(true, sound_.offer(control.get("sessionId").string())); sessionId_ = control.get("sessionId").string();
    const bool epochProtocol=control.get("resizeProtocol").string()=="epoch-v1";const auto requestedEpoch=control.get("epoch").number(0);if(requestedEpoch<0||requestedEpoch>65535||std::floor(requestedEpoch)!=requestedEpoch)throw std::runtime_error("Invalid stream epoch");mediaEpoch_=epochProtocol?uint16_t(requestedEpoch):0;
    std::string epochFields=epochProtocol?",\"sessionId\":"+jsonQuote(sessionId_)+",\"epoch\":"+std::to_string(mediaEpoch_.load()):"";
    const bool resized=epochProtocol&&!control.get("resizeId").string().empty();if(resized)epochFields+=",\"requestId\":"+jsonQuote(control.get("requestId").string())+",\"resizeId\":"+jsonQuote(control.get("resizeId").string());
    // A resize restart reports where its time went (resize_stages.hpp).
    const auto resizeStages=resized?std::optional<ResizeStages>(resizeStagesFrom(control)):std::nullopt;
    if (sessionId_.empty() || sessionId_.size() > 80 || sessionId_.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::string::npos) throw std::runtime_error("Invalid paired session id");
    // Only the broker that granted input-latency-v1 sends its marker here; a
    // resize restart of the same session carries it again (fresh tagger epoch).
    inputLatency_.configure(control);
    observability_.configure(control);
    // Fixed 4-100 Mbps, or auto (bitrate-adaptive-v1) with a start and ceiling.
    // The socket owner (service, or a direct host) runs the controller.
    const auto rate = adaptiveBitrateRequest(control);
    if (bridge_ || !local_) adaptive_.start(sessionId_, rate, int(std::clamp(control.get("fps").number(60), 1.0, 240.0)), [this](const std::string& session, int value) { if (bridge_) bridge_->bitrate(session, value); else requestedBitrate_.store(value); });
    udpEligible_ = rate.adaptive && control.get("monitor").string() != "all";udpRelativeAllowed_=relativeMouseSessionRequested(control);
    if (bridge_) { active_ = true; bridge_->start(control, [this](bool isText, std::vector<uint8_t> bytes) { enqueue({isText, std::move(bytes)}); }); return; }
    // A resize restarts the encoder of the same session at its last auto rate.
    if (autoSession_ != sessionId_) { autoSession_ = sessionId_; autoBitrate_ = 0; requestedBitrate_ = 0; }
    const int resumeBitrate = rate.adaptive ? autoBitrate_.load() : 0;
    // Viewport streams encode the source at its own size within the pixel
    // budget (administrator setting "videoPixelBudget"; stream_encode_size.hpp).
    const bool viewportLimits = control.get("viewportEncoderLimitsProtocol").string() == "separate-v1";
    // stream-size-v1 (stream_size.hpp): no fixed budget; the client decoder's
    // limits and measured load, this Host's measured load and an optional
    // administrator cap. Its box may be portrait (two per-side ceilings).
    std::optional<DecoderLimits> sizeLimits; std::optional<uint64_t> pixelCap;
    if (viewportLimits) sizeLimits=streamSizeRequest(control);
    if (sizeLimits) { try { pixelCap = streamPixelCap(readPublicConfig()); } catch (...) { pixelCap.reset(); } }
    clientDecoder_ = 0;
    const bool sizesV2=streamSizeV2(control);
    const auto limit=[&](const char* key,double fallback,double maximum){const auto n=control.get(key).number(fallback);if(!std::isfinite(n)||n!=std::floor(n)||n<(sizesV2?16:128)||n>maximum)throw std::runtime_error("encoder_format_unsupported");return int(n);};
    const int maximumWidth=limit("width",1920,sizesV2?double(ownedOutputMaxSide):3840.0),maximumHeight=limit("height",1080,sizesV2?double(ownedOutputMaxSide):(sizeLimits?3840.0:2160.0));
    const int fps = int(std::clamp(control.get("fps").number(60), 1.0, 240.0)), bitrate = rate.bitrate;
    uint64_t pixelBudget = streamPixelBudgetDefault;
    if (viewportLimits && !sizeLimits) { try { pixelBudget = streamPixelBudget(readPublicConfig()); } catch (...) { pixelBudget = streamPixelBudgetDefault; } }
    const auto sourceNumber=[&](const char* key,double minimum,double maximum){const auto n=control.get(key).number(minimum-1);if(!std::isfinite(n)||n!=std::floor(n)||n<minimum||n>maximum)throw std::runtime_error("Validated virtual display geometry required");return int(n);};
    const LONG sourceLeft=LONG(sourceNumber("captureLeft",INT32_MIN,INT32_MAX)),sourceTop=LONG(sourceNumber("captureTop",INT32_MIN,INT32_MAX));const int sourceWidth=sourceNumber("captureWidth",16,INT32_MAX),sourceHeight=sourceNumber("captureHeight",16,INT32_MAX);
    if(!checkedFrameLayout(uint64_t(sourceWidth),uint64_t(sourceHeight),false)||!displayRectangleFits(sourceLeft,sourceTop,uint64_t(sourceWidth),uint64_t(sourceHeight)))throw std::runtime_error("Validated virtual display geometry required");
    const RECT source{sourceLeft,sourceTop,sourceLeft+sourceWidth,sourceTop+sourceHeight};const auto selectedCapture=parseCaptureSelection(control,source);
    // With a keeper (layout_keep.hpp) the capture thread looks at the monitors first, where the layout can be put back.
    const bool captured=show==lockstream::Show::desktop;
    if(!layoutKeeper_&&captured)validateCaptureSelection(selectedCapture,currentCaptureMonitors());
    input_.area(source);systemInputNow_=false;systemButtons_.clear();systemInputArea(control.get("sessionId").string(),source);if(captured)watchReach(control.get("sessionId").string());const std::wstring device=wide(control.get("displayDeviceName").string());const bool audioRequested=control.get("audio").boolean(true),audioOpusRequested=opusAudioRequested(control);
    // speaker-mute-v1 (speaker_mute.hpp): only the session worker's stream of a command carrying the broker's marker (a physical PC).
    // Not at a lock screen that this session has not been past yet.
    const bool speakerMute=local_&&speakerMuteSessionRequested(control)&&(show!=lockstream::Show::lockScreen||(lockBase_.session==sessionId_&&lockBase_.entered));
    // cursor-v1: only a session.start carrying the granted marker separates it.
    configureCursor(control,source);textInput_=textInputSessionRequested(control);touchInput_=touchInputSessionRequested(control);edgeGrab_=edge::edgeGrabSessionRequested(control);penInput_=penInputSessionRequested(control);relativeMouse_=relativeMouseSessionRequested(control);configureCaret(control,source);configureCursorEcho(control);configureBackground(control);const bool cursorSeparated=cursorSeparated_,cursorEchoAllowed=cursorSeparated&&cursorEchoGranted_;
    const bool lockMarked=local_&&!bridge_&&lockstream::requested(control),noConsole=lockMarked&&!lockstream::hasConsole(control);lockShown_=show==lockstream::Show::lockScreen;
    streamStop_ = false; active_ = true; if (local_) stopped_ = false;
    capture_ = std::thread([this, lockMarked, noConsole, show, maximumWidth, maximumHeight, fps, bitrate,source,sourceWidth,sourceHeight,device,audioRequested,audioOpusRequested,selectedCapture,epochFields,resized,session=sessionId_,rate,resumeBitrate,cursorSeparated,cursorEchoAllowed,viewportLimits,sizesV2,pixelBudget,sizeLimits,pixelCap,resizeStages,startBegan,speakerMute] {
      speakerMuteFlush();
      const char* failureReason="encoder_failed";uint32_t captureStage=1;
      // The first stream.info completes a resize restart (the service then
      // clears it): a later failure ends the stream, it is no resize failure.
      // lock-stream-v1: the lock screen and the desktop after it go on in an epoch that was announced before.
      bool announced=lockMarked&&lockBase_.session==session&&lockBase_.epoch==mediaEpoch_.load()&&lockBase_.announced;
      // Reports a failure once: from the capture loop before its capture,
      // encoder, cursor and watch threads are torn down (any of them may wait
      // on Windows while a display mode changes), else after an early failure.
      bool notified=false;
      const auto failed=[&](const char* what){
        if(notified)return;notified=true;
        // lock-stream-v1: Windows locked under a marked stream, or the desktop is not all there yet after its unlock. This
        // capture ends without a word to the client, and the service has the lock screen shown instead.
        // Told to stop already (the service's word of the same lock came as this capture was failing for it), it has no word
        // at all: what takes its place goes on in this session, and "stream.unavailable" would end that.
        if(lockMarked&&(streamStop_||stopped_))return;
        if(lockMarked&&show!=lockstream::Show::lockScreen&&lockGivesWay(session,captureStage,what))return;
        streamStop_ = true; active_ = false; sound_.hush(); input_.reset();try{if(captureDiagnostic_)captureDiagnostic_(captureStage,streamCaptureFailureCode(what));}catch(...){ }report(L"화면 전송 중단: " + wide(what));failureReason=streamCapturePublicFailure(what,failureReason,sizesV2);if(!interactiveDesktopAvailable())failureReason="no_interactive_session";
        if (local_) text(captureFailureNotice(resized,announced,epochFields,session,failureReason)); else closeTransport();
      };
      try {
        StreamPowerActivity powerActivity;
        if (!powerActivity.active()) report(L"화면 절전 방지 요청을 적용하지 못했습니다. Windows 전원 설정을 확인하세요.");
        // Capture/encode (and x264's slice threads, WARP and this worker's
        // input injection) preempt normal-priority applications while streaming.
        StreamPriority priority;
        Runtime runtime;
        // A viewport stream (separate-v1 encoder limits) is encoded at its own
        // size up to the Host's pixel budget; the box is only a ceiling
        // (stream_encode_size.hpp). Every other stream keeps the released box
        // fit, whose relays and clients require that exact size.
        const double boxScale = std::min({1.0, double(maximumWidth) / sourceWidth, double(maximumHeight) / sourceHeight});
        // stream-size-v1: the scale controller owns the picture size (and may
        // restart the encoder at another scale; see the statistics below).
        std::optional<EncodeScaleController> scaler;
        // A reduction learned on a GDI copy (17-33 ms a frame) says nothing about a WGC capture (capture_wgc_retry.hpp).
        EncodeScaleMemory recalled = recallScale(session); if (recalled.gdi) recalled = {};
        if (sizeLimits) scaler.emplace(StreamSizeBounds{sourceWidth, sourceHeight, fps, maximumWidth, maximumHeight, *sizeLimits, pixelCap}, recalled);
        const std::pair<int, int> encodeSize = scaler ? scaler->size() : viewportLimits
            ? streamEncodeSize(sourceWidth, sourceHeight, maximumWidth, maximumHeight, fps, pixelBudget)
            : std::pair<int, int>{std::max(16, int(sourceWidth * boxScale) & ~1), std::max(16, int(sourceHeight * boxScale) & ~1)};
        int width = encodeSize.first, height = encodeSize.second;
        // Auto never goes below the measured MFT floor of this geometry.
        int floorBitrate = std::min(adaptiveBitrateFloor(width, height, fps), rate.maximum);
        int applied = rate.adaptive ? std::clamp(resumeBitrate ? resumeBitrate : bitrate, floorBitrate, rate.maximum) : bitrate;
        // Lossless tiles of an auto session use the part of the target that
        // video leaves unused (one shared rate); updated by this thread.
        std::atomic<size_t> tileShare{size_t(applied) / 8}; std::deque<std::pair<Clock::time_point, size_t>> recentVideo; size_t recentVideoBytes = 0;
        // In place (optional) so that a stream-size-v1 rescale can rebuild them
        // at a new size behind the same references.
        std::optional<Capture> captureSlot; std::optional<Encoder> encoderSlot;
        // media_warmup.hpp: when this capture ends, its device goes to the next
        // capture of this worker (a resize restart) instead of being released.
        struct KeepCaptureDevice{CaptureDevices& devices;std::optional<Capture>& capture;~KeepCaptureDevice(){try{if(capture)devices.keep(capture->sharedDevice());}catch(...){ }}}keepCaptureDevice{captureDevices_,captureSlot};
        // encoder_early.hpp: declared after the two slots, so its thread has ended before they go.
        EarlyEncoderOpen earlyEncoder;
        const StreamMemoryShape initialMemory{uint32_t(sourceWidth),uint32_t(sourceHeight),uint32_t(width),uint32_t(height),true};
        validateStreamMemory({&initialMemory,1});
        // Audio starts first: its loopback device opens while the capture and
        // the encoder are created instead of after them (stream.info waits
        // for it). Its packets and the video share this time base.
        const auto epoch=mediaEpoch_.load();
        if(!lockMarked)lockBase_={};else if(lockBase_.session!=session||lockBase_.epoch!=epoch)lockBase_={session,epoch,Clock::now(),false};
        const auto beginning = lockMarked ? lockBase_.began : Clock::now();
        // Windows' clock may lie over a desktop that is not locked, or its display be off. Once in a session, before its first picture: no later size moves the mouse.
        if(lockMarked&&show==lockstream::Show::desktop&&lockClock_!=session&&lockLook_.front&&lockLook_.dark&&lockLook_.wake&&lockLook_.press){
          const auto clock=lockstream::takeClockAway({lockLook_.front,lockLook_.dark,lockLook_.wake,lockLook_.press,[this]{return streamStop_||stopped_||!lockLook_.unlocked();},[]{return uint64_t(GetTickCount64());},[](uint32_t ms){std::this_thread::sleep_for(std::chrono::milliseconds(ms));}});
          if(!streamStop_&&!stopped_)lockClock_=session;
          if((clock.there||clock.lit)&&captureDiagnostic_)try{captureDiagnostic_(lockstream::recordStage,clock.there?lockstream::record(lockstream::Record::clock,clock.keys|(clock.gone?0u:256u)):lockstream::record(lockstream::Record::lit,0));}catch(...){ }
        }
        // Windows is locked already: no capture, no sound device; the lock screen first (failed()).
        if(lockMarked&&show!=lockstream::Show::lockScreen&&!lockLook_.unlocked())throw std::runtime_error(secureDesktopUnavailable);
        (void)audioCapture_.takeJson();  // an earlier stream's leftovers
        // sound-over-size-v1 (stream_sound.hpp): the sound of the same session that went on over a change of the size, else a new one.
        if(!audioRequested)sound_.stop();
        else if(const StreamSound::Form form{session,audioOpusRequested,speakerMute};!sound_.adopt(form)){
          // audio-opus-v1 (opus_audio.hpp): Opus where the broker granted it and
          // the encoder starts; stream.info states the format either way.
          std::optional<OpusAudioEncoder> opusEncoder; if (audioOpusRequested) opusEncoder = OpusAudioEncoder::create();
          const bool opusStarted = opusEncoder.has_value();
          sound_.start(form, opusStarted, beginning, [this, session, beginning, opus = std::move(opusEncoder), speakerMute](StreamSound::Line& line) mutable {
            const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            // audio_capture_control.hpp: the capture opens again after any error or default device change until the
            // stream stops; each start, failure, restart and change is a fixed record (hostAction 297 in the service).
            // speaker_mute.hpp: with the marker the capture is process loopback where Windows has it, and only that
            // capture lets this worker's session mute the PC's default endpoint (hostAction 298).
            // The stream.info says whether there is a device now; the sound of one that comes later goes out all the same.
            const AudioProcessCapture speaker = speakerMute_.hooks();
            // virtual_speaker.hpp: a desktop without a sound device is told to the service, which brings one.
            std::optional<OutputWatch> outputs; if (local_) outputs.emplace(soundOutputAccess(session));
            try { check(com, "Audio COM startup"); Loopback loopback(speakerMute ? &speaker : nullptr); const bool available = loopback.available(); line.opened(available); if (!available) audioCaptureRecord(loopback.failureRecord()); if (line.begins()) loopback.run(line.stopping(), beginning, [&line](std::vector<uint8_t> bytes) { line.out(std::move(bytes)); }, &audioCapture_, opus ? &*opus : nullptr, [this](uint32_t value) { audioCaptureRecord(value); }, outputs ? &*outputs : nullptr, &line); }
            catch (...) { report(L"소리 캡처를 사용할 수 없습니다. 화면 연결은 유지합니다."); }
            if (SUCCEEDED(com)) CoUninitialize();
          });
        }
        const bool audioOpus = audioRequested && sound_.opus();
        const auto audioAnswer=[&]{return audioRequested&&sound_.available(std::chrono::seconds(3));};
        // Right before the stream.info of this epoch: from here on the sound counts from this stream's beginning.
        const auto audioGo=[this,epoch,beginning]{sound_.turn(epoch,beginning);};
        if(show!=lockstream::Show::desktop){
          const std::string scale=scaler?",\"encodeScale\":"+std::to_string(scaler->scalePermille())+",\"encodeLimit\":\""+encodeLimitName(scaler->reason())+'"':std::string();
          lockLoop({session,epochFields,scale,source,width,height,fps,applied,floorBitrate,rate,cursorSeparated,show==lockstream::Show::asItIs,noConsole,beginning},
            // Nothing is heard at the lock screen, and a desktop without a device gets the Host's speaker once it is entered: no sound is told only then.
            [&]{return streamAudioInfoJson(audioRequested&&(show!=lockstream::Show::asItIs||audioAnswer()),audioOpus);},audioGo,failureReason,captureStage,announced);
          throw CaptureStopped{};
        }
        // layout-keep-v1 (layout_keep.hpp): Windows laying its displays out again does not end this stream.
        LayoutKeep layoutKeep(layoutKeeper_,[this](uint32_t value){if(captureDiagnostic_)captureDiagnostic_(layoutKeepRecordStage,value);});
        const auto stopping=[this]{return streamStop_||stopped_;};
        // capture_follow.hpp: the output this capture reads now. An application
        // may change its mode under the stream; the announced source stays
        // sourceWidth x sourceHeight and the picture keeps its size.
        RECT current=source;CaptureSelection selection=selectedCapture;
        auto stages=resizeStages.value_or(ResizeStages{});auto stageBegan=std::chrono::steady_clock::now();
        // media_start_stages.hpp: an initial start's own steps, for the service's first-video record.
        MediaStartStages mediaStages;mediaStages.preMs=resizeStageMs(startBegan,stageBegan);
        failureReason="capture_failed";captureStage=2;
        // Where the first capture is made: the command's place, or where the output settled (settleCaptureStart). The
        // stream then follows it before its first picture (stage 6 below), like any later change.
        RECT startRect=source;
        if(selectedCapture.monitors.size()==1&&!device.empty()){
          LayoutKeep::Look look(layoutKeep,LayoutPlace::start,stopping);
          const auto found=settleCaptureStart(selectedCapture,currentCaptureMonitors,[&device]{return currentDisplayModeRect(device);},look,streamStop_);
          if(!found)throw CaptureStopped{};
          startRect=*found;
        }else validateCaptureSelection(selectedCapture,currentCaptureMonitors());
        captureStage=3;
        // media_warmup.hpp retryWgcOnDevice: the WGC tries below build again on the device this build is given.
        std::shared_ptr<ID3D11Device> startDevice;
        {auto warmDevice=captureDevices_.take();mediaStages.warm=captureDevices_.lastTake();startDevice=warmDevice;auto step=std::chrono::steady_clock::now();mediaStages.deviceMs=resizeStageMs(stageBegan,step);
         // encoder_early.hpp: with a device handed over, the encoder opens on it beside the capture's build, on a thread
         // of the worker's multithreaded apartment like this one. The values are this start's own, copied.
         // Two threads use the device from here on, so its context is serialized first (shareCaptureDevice).
         if(warmDevice){shareCaptureDevice(warmDevice.get());const auto adapter=captureDeviceGpuAdapter(warmDevice.get());earlyEncoder.begin(adapter,warmDevice.get(),[this,&encoderSlot,width,height,fps,applied,adapter,device=warmDevice]{
           struct Apartment{HRESULT entered=CoInitializeEx(nullptr,COINIT_MULTITHREADED);~Apartment(){if(SUCCEEDED(entered))CoUninitialize();}}apartment;
           captureDevices_.awaitEncoder();encoderSlot.emplace(width, height, fps, applied,EncoderTuning{},EncoderBackend::automatic,adapter,device.get());});}
         mediaStages.capHold=captureService_.standing();captureSlot.emplace(width, height, startRect, std::move(warmDevice));mediaStages.captureMs=resizeStageMs(step,std::chrono::steady_clock::now());
         const auto built=captureSlot->buildStages();mediaStages.capGdiMs=built.gdiMs;mediaStages.capDeviceMs=built.deviceMs;mediaStages.capItemMs=built.itemMs;mediaStages.capPoolMs=built.poolMs;mediaStages.capSessionMs=built.sessionMs;mediaStages.capStartMs=built.startMs;mediaStages.capListMs=built.listMs;}
        Capture& capture=*captureSlot;
        // capture_wgc_retry.hpp: WGC made while Windows still applies the new mode can fail and leave a GDI copy (17-33 ms a
        // frame). A start or a resize tries again a few times before the encoder opens on the capture's device; a capture
        // still on GDI tries WGC now and then while it streams. Records: hostAction 200 stage 251 (on GDI; the WGC failure)
        // and 252 (WGC again; ms on GDI).
        WgcRetry wgcRetry;
        const auto onGdi=[&]{return std::string_view(capture.backend())=="gdi";};
        const auto noteCapture=[&]{
          const auto record=[&](uint32_t stage,uint32_t value){if(captureDiagnostic_)try{captureDiagnostic_(stage,value);}catch(...){ }};
          if(wgcRetry.built(onGdi(),Clock::now()))record(wgcFailedStage,wgcFailureCode(capture.backendError()));
          if(const auto lasted=wgcRetry.takeRecovered())record(wgcRecoveredStage,uint32_t(std::clamp<int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(*lasted).count(),0,INT32_MAX)));
        };
        // Each try is built on the device the capture before it was given (media_warmup.hpp retryWgcOnDevice), so an
        // encoder opened on it stands. A try that throws gets the capture back as it was made the first time (it
        // throws as before when that fails too).
        const auto retryWgcStart=[&](RECT rect,std::shared_ptr<ID3D11Device> first){
          retryWgcOnDevice(captureDevices_,std::move(first),onGdi,[&]{return streamStop_||stopped_;},[](std::chrono::milliseconds wait){std::this_thread::sleep_for(wait);},
            [&](const std::shared_ptr<ID3D11Device>& given){try{captureSlot.reset();captureSlot.emplace(width,height,rect,given);}catch(...){captureSlot.reset();captureSlot.emplace(width,height,rect,std::shared_ptr<ID3D11Device>{});}},
            noteCapture);
        };
        {const auto retryBegan=std::chrono::steady_clock::now();retryWgcStart(startRect,std::move(startDevice));mediaStages.wgcMs=resizeStageMs(retryBegan,std::chrono::steady_clock::now());}
        stages.captureMs=resizeStageMs(stageBegan,std::chrono::steady_clock::now());stageBegan=std::chrono::steady_clock::now();
        // The early open stands only for the capture as it is now (after its WGC retries). Anything else is dropped
        // and opened as a start always did, where a failure is this start's encoder failure.
        failureReason="encoder_failed";captureStage=4;
        {mediaStages.early=earlyEncoder.settled(capture.adapterLuid(),capture.gpuDevice());mediaStages.encoderOpenMs=earlyEncoder.openMs();
         if(mediaStages.early!=earlyOpenUsed){const auto openBegan=std::chrono::steady_clock::now();encoderSlot.reset();captureDevices_.awaitEncoder();encoderSlot.emplace(width, height, fps, applied,EncoderTuning{},EncoderBackend::automatic,capture.adapterLuid(),capture.gpuDevice());mediaStages.encoderOpenMs=resizeStageMs(openBegan,std::chrono::steady_clock::now());}}
        Encoder& encoder=*encoderSlot;
        // path_frame_rate.hpp: with an encoder that can be told the paced rate, the frame rate follows the automatic
        // target and the rate's floor is that of the lowest frame rate. Any other encoder keeps its rate and floor.
        std::optional<PathFrameRate> pathRate; int pacedFps = encoder.captureFps();
        // arrival_frame_rate.hpp: such an encoder is told the rate changed pictures have really come at, when the
        // stream has shown one below its pacing (toldFps; the desktop's rate outlives a new encoder).
        ArrivalFrameRate arrival; int toldFps = pacedFps;
        const auto followPath = [&] { pathRate.reset(); pacedFps = toldFps = encoder.captureFps(); if (rate.adaptive && encoder.setFrameRate(pacedFps)) pathRate.emplace(fps); floorBitrate = std::min(adaptiveBitrateFloor(width, height, pathRate ? pathRate->lowest() : fps), rate.maximum); };
        followPath();
        stages.encoderMs=resizeStageMs(stageBegan,std::chrono::steady_clock::now());mediaStages.encoderMs=stages.encoderMs;const auto setupBegan=std::chrono::steady_clock::now();
        const auto observeEncoderOutput=[this,session](const EncoderOutputObservation& output){const auto packet=encoderUsagePacket({session,0,{"0",mediaEpoch_.load(),encoderDiagnostic(output.backend,output.hardware,output.softwareFallbackCode)}});if(!packet.empty())text(packet);};
        // encoder_gpu_retry.hpp: each step of a way back to the GPU encoder, as a fixed
        // record (hostAction 200 stage 245, error = kind | attempt << 8 | GPU code << 16).
        const auto observeGpuRetry=[this](uint32_t kind,uint32_t attempt,uint32_t code){try{if(captureDiagnostic_)captureDiagnostic_(45,gpuRetryRecordValue(kind,attempt,code));}catch(...){ }};
        const auto observePace=[this](uint32_t value){if(captureDiagnostic_)captureDiagnostic_(encodePaceRecordStage,value);};
        if(local_)try{encoder.setOutputObserver(observeEncoderOutput);encoder.setGpuRetryObserver(observeGpuRetry);encoder.setPaceObserver(observePace);}catch(...){ }
        // gpu-capture-v1 (gpu_capture.hpp): with NVENC on the capture's own device
        // a tick's picture stays on the GPU whenever nothing reads its pixels.
        // Armed again after every capture/encoder rebuild. Fixed record:
        // hostAction 200 stage 243 (the arm result, and why a GPU path ended).
        gpucapture::GpuPathSession gpuPath([this](uint32_t record){if(captureDiagnostic_)captureDiagnostic_(gpucapture::gpuPathStage,record);});
        const auto armGpu=[&]{gpuPath.armed(capture.armGpuOutput(encoder.textureDevice(),hardwareEncoderBackend(encoder.backend()),hardwareEncoderBackend(encoder.backend())));};
        armGpu();
        // A driver reset takes the encoder's device with the capture's. Every capture made again leaves through dropCapture,
        // and once one stands the encoder is opened anew beside it (its steps: observeGpuRetry).
        bool deviceLost=false;
        const auto dropCapture=[&]{
          if(const uint32_t reason=captureSlot?captureSlot->deviceLost():0){deviceLost=true;if(captureDiagnostic_)try{captureDiagnostic_(captureDeviceLostStage,reason);}catch(...){ }}
          captureSlot.reset();
        };
        const auto renewEncoder=[&]{if(deviceLost)encoder.renewDevice(capture.adapterLuid(),capture.gpuDevice());deviceLost=false;};
        // stream_gpu_priority.hpp: the worker's GPU scheduling while it streams
        // (a hardware capture only; every capture rebuild raises its device again).
        // Fixed record: hostAction 200 stage 242 (what was applied).
        std::optional<StreamGpuPriority> gpuPriority;bool gpuThread=false;
        const auto raiseCaptureGpu=[&]{if(gpuPriority&&gpuPriority->attempted())gpuThread=capture.raiseGpuThreadPriority();};
        if(local_){gpuPriority.emplace(capture.adapterLuid());raiseCaptureGpu();try{if(captureDiagnostic_&&gpuPriority->attempted())captureDiagnostic_(42,gpuPriority->diagnostic(gpuThread));}catch(...){ }}
        // cursor-v1: no cursor in the video; its records follow the first IDR.
        // Shared with the cursor-echo-v1 poller below.
        std::optional<cursor::SharedChannel> cursorChannel;
        // worker.pointer.absent (pointer_device.hpp): with no mouse on this PC Windows hides the pointer, in
        // the video and as a record alike; the service then plugs in the Host's own mouse (once per epoch).
        cursor::PointerAsk pointerAsk;
        if (cursorSeparated) { capture.composeCursor(false); cursorChannel.emplace(source, cursor::Channel::Allocate([this, session] { return cursorIds_.next(session); })); }
        // hostAction 200 stage 248 when this epoch ends: why the pointer was shown or hidden (cursor_channel.hpp
        // CursorDiagnosis, counts only). Destroyed before the channel it reads.
        std::function<void(uint32_t,uint32_t)> cursorRecordSink=[this](uint32_t stage,uint32_t value){if(this->captureDiagnostic_)this->captureDiagnostic_(stage,value);};
        struct CursorEpochRecord {
          std::optional<cursor::SharedChannel>& channel; std::function<void(uint32_t,uint32_t)> record;
          ~CursorEpochRecord(){ if(!channel||!record)return; try{ for(const auto value:channel->diagnosis().records()) record(cursor::cursorRecordStage,value); }catch(...){ } }
        };
        CursorEpochRecord cursorEpochRecord{cursorChannel,std::move(cursorRecordSink)};
        capture.observeReadback(observability_.enabled());ReadbackObservation readback;
        // cursor-echo-v1: while the client holds the mouse, the VM's real cursor
        // position as it changes (its own thread; ends with this capture).
        std::optional<cursor::EchoPoller> cursorEcho;
        if (cursorChannel && cursorEchoAllowed)
          cursorEcho.emplace(cursorEchoRequest_, cursorEchoWake_.handle, cursor::readObservation, [this, &cursorChannel, beginning](const cursor::Observation& seen, bool fresh) {
            const auto pts = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - beginning).count());
            cursorChannel->echo(seen, fresh, hostMonotonicUs(), [&](const std::vector<uint8_t>& record) { enqueue({false, mediaPacket(cursor::mediaKind, pts, record)}); });
          });
        stageBegan=std::chrono::steady_clock::now();mediaStages.setupMs=resizeStageMs(setupBegan,stageBegan);
        captureStage=5;const bool audioAvailable = audioAnswer();
        stages.audioMs=resizeStageMs(stageBegan,std::chrono::steady_clock::now());mediaStages.audioMs=stages.audioMs;
        // Sent before the stream.info, so the service holds it when the first video's record is written. Only the
        // session worker's first start of a session that gets this far: a later one is a resize restart, which reports
        // its own, and a direct Host has no service to read it. The command's shape does not tell them apart: a first
        // start with a viewport carries a requestId and resizeId like a resize (Host 1.1.57 judged by that and sent
        // nothing for every current app).
        if(local_&&mediaStartStagesDue(mediaStagesSession_,session))try{mediaStages.workerMs=resizeStageMs(startBegan,std::chrono::steady_clock::now());text(mediaStartStagesPacket(session,mediaStages));mediaStagesSession_=session;}catch(...){ }
        // stream-size-v1 pictures also state their scale of the source and why.
        // Only the first one of a resize restart carries its stages.
        const auto announce = [&] { std::ostringstream info; info << "{\"type\":\"stream.info\",\"codec\":\"h264\",\"width\":" << width << ",\"height\":" << height << ",\"sourceWidth\":" << sourceWidth << ",\"sourceHeight\":" << sourceHeight << ",\"captureBackend\":"<<jsonQuote(capture.backend())<<",\"fpsTarget\":" << fps << (pathRate ? ",\"fpsFloor\":" + std::to_string(pathRate->lowest()) : std::string()) << ",\"bitrate\":" << applied << (rate.adaptive ? ",\"bitrateMode\":\"auto\",\"bitrateMax\":" + std::to_string(rate.maximum) : std::string()) << ",\"audio\":" << streamAudioInfoJson(audioAvailable, audioOpus) << (scaler ? ",\"encodeScale\":" + std::to_string(scaler->scalePermille()) + ",\"encodeLimit\":\"" + encodeLimitName(scaler->reason()) + '"' : std::string()) <<epochFields;
          if(resizeStages&&!announced){stages.startMs=resizeStageMs(startBegan,std::chrono::steady_clock::now());info<<",\"resizeStages\":"<<resizeStagesJson(stages);}
          info<<'}'; text(info.str()); };
        audioGo(); announce(); announced = true; if(lockMarked)lockBase_.announced=lockBase_.entered=true;
        uint64_t captured = 0, encoded = 0, bytes = 0; auto measured = Clock::now(), next = measured;
        StreamMetricsWindow metrics; EncodeHostWindow scaleWindow;
        std::optional<FrameEncodePolicy> policySlot(std::in_place, size_t(width)*height*3/2,FrameRefinement::forCbr(applied,fps)); FrameEncodePolicy& encodePolicy=*policySlot;
        // A refinement output (the unchanged picture re-sent for detail) does
        // not reduce the share: the tiles make that picture exact anyway, and
        // refinement of photo-like content kept the share near zero for up to
        // 1.5 s, so the screen took 1.9 s instead of 1.0 s to become lossless
        // (encoder_benchmark "photo" 1264x760).
        const auto shareTiles = [&](size_t frameBytes) {
          const auto now = Clock::now(); recentVideo.push_back({now, frameBytes}); recentVideoBytes += frameBytes;
          while (now - recentVideo.front().first > std::chrono::milliseconds(500)) { recentVideoBytes -= recentVideo.front().second; recentVideo.pop_front(); }
          const size_t used = recentVideoBytes * 2, target = size_t(applied) / 8;  // bytes per second over 0.5 s
          tileShare = target > used ? target - used : 0;
        };
        bool answerLoss = false;  // the next video answers a udp-media-v1 LOSS (marked for the service's UDP leg)
        // stream.stats "stall" (stall forensics, fixed numbers per ~1 s window): the longest gap between two encoder outputs and between two captured frames, the wait/capture/convert/encode (ms) of the tick whose output ended that encode gap, IDRs out, key frame requests taken, bitrate changes applied and the lowest target (kbps).
        // changeLate: the longest time from the start of the tick before a changed picture to its encode (its pts), the
        // part of a client's display gap the Host owes while the picture changed (about one period normally; an idle
        // screen's 1 s refreshes never count). The client's own gap past the frames' pts spacing is the rest.
        struct { Clock::time_point lastOutput{},lastFresh{},waitBegan{},lastTick{}; double encodeGap=0,captureGap=0,wait=0,capture=0,convert=0,encode=0,tickWait=0,changeLate=0; uint32_t keyFrames=0,keyRequests=0,steps=0,lossAnswers=0,lossKeys=0; int targetMinKbps=0; bool gapTick=false; } stall;
        // The window's time outside the measured stages (skipped ticks by reason, pacing lateness, the unmeasured tail):
        // appended to "stall" (capture_loop_stats.hpp). Observational only.
        CaptureLoopStats loopStats;
        const auto emit = [&](Frame frame) { const auto outputUs=uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-beginning).count());if(!encodePolicy.output(frame.ptsUs,frame.key,outputUs,frame.bytes.size()))throw std::runtime_error("Encoder output timestamp did not match a submitted frame");encoded++; bytes += frame.bytes.size(); if(rate.adaptive)shareTiles(encodePolicy.lastOutputRefinement()?0:frame.bytes.size());
          {const auto at=Clock::now();if(stall.lastOutput!=Clock::time_point{}){const double gap=std::chrono::duration<double,std::milli>(at-stall.lastOutput).count();if(gap>stall.encodeGap){stall.encodeGap=gap;stall.gapTick=true;}}stall.lastOutput=at;if(frame.key)++stall.keyFrames;}
          // input-latency-v1: the tag precedes exactly the video packet it names.
          // A worker's tag also carries the encoder output time for its service.
          if(const auto tag=inputLatency_.output(frame.ptsUs,mediaEpoch_.load(),bool(local_)))text(*tag);
          const bool key = frame.key;
          enqueue({false, mediaPacket(1, frame.ptsUs, frame.bytes, frame.key, std::exchange(answerLoss, false))});
          // lock-stream-v1: the desktop is in the picture again.
          if (lockReturning_.load(std::memory_order_relaxed)) { lockReturning_ = false; lockRetries_ = 0; }
          if (key && cursorChannel) cursorChannel->keyFrame(); };
        // Lossless tiles start only after this session's client opted in.
        // losslessRetired: the client was told to drop every tile (losslessStreamTick).
        std::unique_ptr<LosslessTileSource> lossless;std::unique_ptr<ParallelWork> losslessHelper;CapturedComposedFrame<Capture> composed(capture);bool losslessRetired=false;uint64_t losslessResyncSeen=losslessResync(session);
        // tiles-keep-v1: a source that ends leaves its last sequence for the next one of this session.
        const auto endLossless=[&]{if(lossless){losslessEnded(session,lossless->sequence());lossless.reset();losslessHelper.reset();}};
        struct LosslessEnd{decltype(endLossless)& end;~LosslessEnd(){try{end();}catch(...){}}}losslessEnd{endLossless};
        // The LOSS this tick answers named tile packets the client did not take: the source counts their tiles absent.
        const auto tilesLost=[&]{const uint32_t from=tilesLostRequested_.exchange(0);if(from&&lossless&&losslessKeep(session))lossless->lost(from);};
        uint64_t losslessBytes=0,losslessPackets=0;double losslessMs=0;
        // A software encoder's overload may pace capture below the requested rate (EncodeScaleController::fps).
        auto period = std::chrono::microseconds(1000000 / encoder.captureFps()); FramePacer pacer; FrameCap cap;
        report(audioAvailable ? L"원격 세션 연결됨 · CPU H.264 · 시스템 소리" : L"원격 세션 연결됨 · CPU H.264 · 오디오 장치 없음");
        // The owned selection and the device's geometry, re-checked every
        // 100 ms off this thread (it used to run on every tick; see
        // CaptureTopologyWatch). One synchronous check precedes the first tick.
        // With a keeper it also reports a display that came on beside the outputs (layout_keep.hpp).
        const auto topologyCheck = [&device,&layoutKeep](CaptureSelection expectedSelection, RECT expected) {
          return [&device, expectedSelection = std::move(expectedSelection), expected, alone = layoutKeep.alone()] {
            const auto monitors=currentCaptureMonitors();validateCaptureSelection(expectedSelection,monitors);
            if(!device.empty()){DEVMODEW mode{};mode.dmSize=sizeof(mode);if(!EnumDisplaySettingsExW(device.c_str(),ENUM_CURRENT_SETTINGS,&mode,0)||mode.dmPosition.x!=expected.left||mode.dmPosition.y!=expected.top||int(mode.dmPelsWidth)!=expected.right-expected.left||int(mode.dmPelsHeight)!=expected.bottom-expected.top)throw std::runtime_error("Virtual display geometry changed; reconnect the session");}
            if(alone&&ownedOutputsPlace(expectedSelection.monitors,monitors)==OwnedPlace::beside)throw std::runtime_error(displayBesideCapture);
          };
        };
        std::optional<CaptureTopologyWatch> topology;
        // capture_follow.hpp: an application changed the owned output's mode (a
        // game's exclusive fullscreen at another resolution, or back). Wait until
        // the output settles, rebuild the capture on its new rectangle (the
        // encoder, picture and announced source stay) and move input, cursor and
        // caret onto it. false: the stream is stopping. Throws `reason`, as the
        // stream failed before, when the output does not settle as the same
        // owned single output within captureFollowSettle. A topology check
        // that failed while the output kept its rectangle (Windows briefly
        // unreadable) only re-arms the check; a capture that saw another frame
        // size (`captureChanged`) is always rebuilt.
        // layout-keep-v1 (layout_keep.hpp): where Windows took the output's place itself, the stream's layout is put back
        // first, and the capture is made again also when the output is where it was.
        const bool followable=selection.monitors.size()==1&&!device.empty();
        // tilesRetire: the client drops every tile with the next tick's video before new ones come (the capture is another one).
        Clock::time_point followedAt{},followRecordedAt{};bool tilesAllowed=true,tilesRetire=false;
        // motion-rest-v1 (tile_motion.hpp): tiles rest while the whole picture keeps moving.
        TileMotion tileMotion;uint64_t tileMovesSeen=0;
        // hostAction 200 stage 250: the last reading of a follow that could not hold its output (capture_follow.hpp).
        const auto recordTopology=[&]{
          if(!captureDiagnostic_||selection.monitors.empty())return;
          try{
            std::optional<std::vector<CaptureMonitor>> seen;try{seen=currentCaptureMonitors();}catch(...){}
            captureDiagnostic_(captureTopologyRecordStage,captureTopologyObservation(selection.monitors.front(),seen,currentDisplayModeRect(device),followable));
          }catch(...){ }
        };
        const auto follow=[&](const std::string& reason,bool captureChanged)->bool{
          if(!followable){recordTopology();throw std::runtime_error(reason);}
          struct FollowTime{CaptureLoopStats& stats;Clock::time_point began=Clock::now();~FollowTime(){stats.skipped(CaptureLoopStats::Skip::follow,Clock::now()-began);}}followTime{loopStats};
          topology.reset();
          // No capture: the last try here could not make one (a UAC prompt came meanwhile).
          const bool wgc=captureSlot?std::string_view(capture.backend())!="gdi":!wgcRetry.onGdi();
          // gpu-capture-v1: the rebuilt capture keeps this device (an encoder may take its textures).
          const auto keepDevice=captureSlot?captureSlot->sharedDevice():std::shared_ptr<ID3D11Device>{};
          LayoutKeep::Look look(layoutKeep,LayoutPlace::running,stopping);
          // The time Windows takes to put the layout back is not the output's to settle in.
          const auto clock=[&look]{return Clock::now()-look.asked();};
          const auto deadline=clock()+captureFollowSettle;
          for(;;){
            const auto settled=settledOwnedOutput([&]()->std::optional<RECT>{
                try{const auto monitors=currentCaptureMonitors();if(look.hold(ownedOutputsPlace(selection.monitors,monitors)))return std::nullopt;
                  return followedOwnedOutput(selection.monitors.front(),monitors,currentDisplayModeRect(device));}catch(...){return std::nullopt;}},
              [&](std::chrono::milliseconds step){
                // The layout cannot be put back under a UAC prompt of this unlocked session: its notice now (followOrSecure).
                if(look.refused()&&!interactiveDesktopAvailable()&&ownSessionUnlocked())throw std::runtime_error(secureDesktopUnavailable);
                std::this_thread::sleep_for(step);},clock,deadline,streamStop_);
            if(streamStop_||stopped_)return false;
            if(!settled){recordTopology();throw std::runtime_error(reason);}
            if(!captureChanged&&!look.lost()&&captureSlot&&sameRect(*settled,current)){topology.emplace(topologyCheck(selection,current),std::chrono::milliseconds(100));return true;}
            // At most one rebuild per captureFollowGap (a game may flip modes); the output is read again after it.
            if(followedAt!=Clock::time_point{}&&Clock::now()<followedAt+captureFollowGap){std::this_thread::sleep_until(std::min(followedAt+captureFollowGap,deadline+look.asked()));continue;}
            bool rebuilt=false;
            try{
              dropCapture();captureSlot.emplace(width,height,*settled,keepDevice);
              if(cursorSeparated)capture.composeCursor(false);
              capture.observeReadback(observability_.enabled());raiseCaptureGpu();
              // WGC created while Windows still changes the mode can fall back to GDI, and a graphics card whose driver
              // still starts again is not there yet.
              if(((wgc&&std::string_view(capture.backend())=="gdi")||(keepDevice&&!capture.gpuDevice()))&&clock()+captureFollowStep<deadline)throw std::runtime_error("capture_backend_changed");
              (void)capture.frame();  // the new mode's first frame; throws while it still changes
              rebuilt=true;noteCapture();
            }catch(const std::exception&){
              // A UAC prompt of this unlocked session: its notice now (followOrSecure), not 8 s of a frozen picture.
              if(!interactiveDesktopAvailable()&&ownSessionUnlocked())throw std::runtime_error(secureDesktopUnavailable);
              if(clock()+captureFollowStep>=deadline)throw std::runtime_error(reason);}
            if(!rebuilt){std::this_thread::sleep_for(captureFollowStep);continue;}
            current=*settled;selection.bounds=current;selection.monitors.front().bounds=current;
            renewEncoder();armGpu();
            input_.area(current);cursorArea(current);systemInputArea(session,current);
            if(cursorChannel)cursorChannel->rebase(current,sourceWidth,sourceHeight);
            if(caretGranted_)caret_.configure(session,current);
            // Tiles describe the announced source at its own pixels: none while the output has another size, and again once
            // it is back at that one. The client's decoder keeps running, so the next tick drops
            // every tile it still shows (losslessStreamTick) with an IDR of the new capture.
            tilesAllowed=current.right-current.left==sourceWidth&&current.bottom-current.top==sourceHeight;tilesRetire=true;keyFrameRequested_=true;
            topology.emplace(topologyCheck(selection,current),std::chrono::milliseconds(100));
            followedAt=Clock::now();
            // Fixed record (hostAction 200 stage 241, error = new width<<16|height), at most every 10 s.
            if(captureDiagnostic_&&(followRecordedAt==Clock::time_point{}||followedAt-followRecordedAt>=std::chrono::seconds(10))){followRecordedAt=followedAt;try{captureDiagnostic_(41,(uint32_t(std::min<LONG>(current.right-current.left,0xffff))<<16)|uint32_t(std::min<LONG>(current.bottom-current.top,0xffff)));}catch(...){ }}
            return true;
          }
        };
        try{
        failureReason="capture_failed";captureStage=6;
        // false: stopping, and the loop below does not start.
        try{topologyCheck(selection,current)();topology.emplace(topologyCheck(selection,current),std::chrono::milliseconds(100));}
        catch(const std::exception& error){(void)follow(error.what(),false);}
        // Start of the last tick that captured a new frame or submitted one.
        Clock::time_point lastWork{};
        StillRepaint stillRepaint;uint32_t inputWakesSeen=inputWakes_.load(std::memory_order_relaxed);
        BackgroundPace backgroundPace;
        // secure_desktop_notice.hpp: a UAC prompt of this unlocked session. The notice (NV12 at the encoded size,
        // made on first use and after a rescale) stands in for the capture; no statistics while it shows.
        SecureDesktopNotice secureDesktop;std::vector<uint8_t> noticeNv12;
        constexpr auto noticePeriod=std::chrono::milliseconds(200);
        const auto secureRecord=[&](uint32_t error){if(captureDiagnostic_)try{captureDiagnostic_(secureDesktopNoticeStage,error);}catch(...){ }};
        // One tick of a picture that stands in for the capture (the notice, or the helper's prompt; NV12 at the
        // encoded size), encoded like an idle screen (the policy's refreshes, a key frame on request or loss); the
        // first one drops every tile of the source with its video.
        const auto stillTick=[&](const std::vector<uint8_t>& nv12){
          const auto pts=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-beginning).count();failureReason="encoder_failed";captureStage=8;
          const bool keyFrame=keyFrameRequested_.exchange(false);if(keyFrame){encoder.requestKeyFrame();++stall.keyRequests;}
          if(const uint64_t lost=recoverRequested_.exchange(0)){answerLoss=true;++stall.lossAnswers;if(keyFrame||!encoder.recover(lost-1)){if(!keyFrame)encoder.requestKeyFrame();++stall.lossKeys;}tilesLost();}
          const bool force=keyFrame||answerLoss;
          const EncoderPicture picture{nv12.data(),nullptr,{}};
          std::vector<Frame> outputs;std::optional<LosslessTick> tiled;
          const auto collect=[&]{encoder.encode(picture,uint64_t(pts),[&](Frame output){outputs.push_back(std::move(output));});};
          if(lossless)tiled=losslessRetireTick(*lossless,losslessRetired,[&](bool forced){return encodePolicy.prepare(nv12,uint64_t(pts),forced);},uint64_t(pts),collect,force);
          if(tiled){if(tiled->payload)enqueue({false,mediaPacket(1,uint64_t(pts)-1,*tiled->payload,false)});for(auto& output:outputs)emit(std::move(output));}
          else{const auto decision=encodePolicy.prepare(nv12,uint64_t(pts),force);if(decision.submit)encoder.encode(picture,uint64_t(pts),emit);}
        };
        const auto noticeTick=[&]{
          const size_t noticeBytes=size_t(width)*size_t(height)*3/2;
          if(noticeNv12.size()!=noticeBytes){const auto bgra=secureDesktopNoticePicture(width,height,ui_text::Id::SecureNoticeTitle,secureNoticeLines(noConsole));noticeNv12.assign(noticeBytes,0);bgraToNv12(bgra.data(),noticeNv12.data(),width,height);}
          stillTick(noticeNv12);
        };
        // Role::secure (secure_desktop_switch.hpp): while the secure desktop shows, the service's SYSTEM helper
        // captures the real prompt on the Winlogon desktop and this worker feeds its frames to the same encoder,
        // same session and epoch. Only the service's own user worker with one owned output asks for it; the service
        // routes the client's input to the helper itself. Every helper failure is the notice above, never the end
        // of the stream.
        secure::WorkerSwitch secureSwitch(secureSeq_.load());std::shared_ptr<secure::worker::Mapping> secureMapping;
        std::vector<uint8_t> helperScaled,helperNv12;bool secureOff=false;
        const bool secureCapable=bool(local_)&&!bridge_&&followable&&!session.empty();
        const auto secureSend=[&](const std::string& packet){if(secureCapable)try{text(packet);}catch(...){ }};
        // The desktop is back, or this capture loop ends: no helper is wanted any more.
        const auto secureInputRecords=[&]{
          if(const auto counts=secureSwitch.takeInputCounts())secureInputRecord(*counts);
        };
        const auto secureTeardown=[&]{secureInputRecords();secureOff=false;secureMapping.reset();(void)secureTakeGrant();secureDenied_=0;helperNv12.clear();secureSeq_.store(secureSwitch.seq());if(secureSwitch.reset())secureSend(secure::worker::controlJson(secure::controlStop,session));};
        struct SecureGuard{std::function<void()> f;~SecureGuard(){try{f();}catch(...){ }}} secureGuard{secureTeardown};
        // One tick while the secure desktop shows: the helper's frame when it streams, otherwise the notice.
        // Returns how long this tick may wait for the next one. Nothing the helper side does can end the stream:
        // an error there shows the notice for the rest of this secure desktop.
        // What the last secureFill showed (loopStats): hold, notice or the helper's frame.
        CaptureLoopStats::Skip secureTickKind=CaptureLoopStats::Skip::secureNotice;
        const auto secureFill=[&](const Clock::time_point& now)->std::chrono::milliseconds{
          bool notice=true,hold=false;auto wait=noticePeriod;
          if(!secureOff)try{
            if(auto grant=secureTakeGrant()){const uint32_t seq=grant->seq;if(auto mapping=secure::worker::mapGrant(std::move(*grant))){
              if(secureSwitch.attach(std::shared_ptr<const uint8_t>(mapping,mapping->view),mapping->width,mapping->height,seq))secureMapping=std::move(mapping);}else secureSwitch.denied(seq);}
            if(const uint32_t denied=secureDenied_.exchange(0))secureSwitch.denied(denied);
            const auto tick=secureSwitch.tick(now,secureCapable);
            for(unsigned i=0;i<tick.recordCount;++i)secureRecord(tick.records[i]);
            if(tick.request){if(const auto owned=secure::worker::ownedOutputForRect(current))secureSend(secure::worker::requestJson(session,tick.seq,*owned));else secureSwitch.denied(tick.seq);}
            if(tick.activated)secureSend(secure::worker::controlJson(secure::controlActive,session));
            if(tick.stop){secureInputRecords();secureMapping.reset();secureSend(secure::worker::controlJson(secure::controlStop,session));}
            // The picture changes between the notice and the prompt: an IDR, so no client blends the two.
            if(tick.sourceChanged)keyFrameRequested_=true;
            // The helper was asked for and has not answered yet (at most 2 s): nothing is encoded, so the client
            // keeps the picture it has instead of flashing the notice before every prompt.
            if(tick.hold){hold=true;wait=std::chrono::milliseconds(16);}
            else if(!tick.notice){
              const size_t nvBytes=size_t(width)*size_t(height)*3/2;const auto& bgra=secureSwitch.frame();const uint32_t ow=secureSwitch.frameWidth(),oh=secureSwitch.frameHeight();
              if(bgra.size()!=size_t(ow)*oh*4)throw std::runtime_error("secure_frame_size");
              if(tick.fresh||helperNv12.size()!=nvBytes){
                const uint8_t* picture=bgra.data();
                if(ow!=uint32_t(width)||oh!=uint32_t(height)){helperScaled.resize(size_t(width)*size_t(height)*4);secure::scaleBgra(bgra.data(),ow,oh,helperScaled.data(),uint32_t(width),uint32_t(height));picture=helperScaled.data();}
                if(helperNv12.size()!=nvBytes)helperNv12.assign(nvBytes,0);
                bgraToNv12(picture,helperNv12.data(),width,height);
              }
              notice=false;wait=std::chrono::milliseconds(0);
            }
          }catch(...){
            const bool streamed=secureSwitch.phase()==secure::HelperPhase::active;
            notice=true;hold=false;wait=noticePeriod;secureOff=true;secureMapping.reset();helperNv12.clear();keyFrameRequested_=true;
            try{if(secureSwitch.reset())secureSend(secure::worker::controlJson(secure::controlStop,session));secureRecord(streamed?secure::record244HelperLost:secure::record244HelperLaunchFail);}catch(...){ }
          }
          secureTickKind=hold?CaptureLoopStats::Skip::secureHold:notice?CaptureLoopStats::Skip::secureNotice:CaptureLoopStats::Skip::secureHelper;
          if(hold)return wait;
          if(notice)noticeTick();else{
            secureDesktop.answerable(now);stillTick(helperNv12);
            // cursor-v1: the client draws the pointer itself and would draw it a second time over the helper's
            // frame, which has the secure desktop's pointer composed in. It is told hidden while the prompt shows;
            // the capture's first tick after the return reports the real cursor again.
            if(cursorChannel)try{const auto at=uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-beginning).count());
              cursorChannel->hide(hostMonotonicUs(),[&](const std::vector<uint8_t>& record){enqueue({false,mediaPacket(cursor::mediaKind,at,record)});});}catch(...){ }
          }
          // While the helper streams, the next tick starts with its next frame (or after 16 ms on a still prompt).
          if(!notice){if(secureMapping&&secureMapping->event.value)WaitForSingleObject(secureMapping->event.value,16);else wait=std::chrono::milliseconds(16);}
          return wait;
        };
        // The desktop is back: a new capture on the same output and device (WGC may have lost its item while
        // Winlogon showed), armed again, its first video an IDR. false: it could not be made yet.
        const auto resumeCapture=[&]()->bool{
          const auto keep=captureSlot?captureSlot->sharedDevice():std::shared_ptr<ID3D11Device>{};
          failureReason="capture_failed";captureStage=3;
          // layout-keep-v1: Windows may have laid its displays out again under the prompt, where nothing could be put back. Once:
          // what is still not right then is followed like any other change.
          if(followable){LayoutKeep::Look look(layoutKeep,LayoutPlace::resumed,stopping);try{(void)look.hold(ownedOutputsPlace(selection.monitors,currentCaptureMonitors()));}catch(...){ }}
          try{dropCapture();captureSlot.emplace(width,height,current,keep);}
          catch(const std::exception&){if(!interactiveDesktopAvailable()&&ownSessionUnlocked())return false;throw;}
          noteCapture();
          if(cursorSeparated)capture.composeCursor(false);
          capture.observeReadback(observability_.enabled());raiseCaptureGpu();renewEncoder();armGpu();
          topology.emplace(topologyCheck(selection,current),std::chrono::milliseconds(100));
          keyFrameRequested_=true;captured=encoded=bytes=0;metrics.reset();measured=Clock::now();scaleWindow={};
          return true;
        };
        // The secure desktop also shows as an output that cannot be followed (no capture can be made while it is
        // away): its notice, never the end of the stream while this unlocked session's desktop is away (as for
        // independent outputs, track_source.hpp followOrSecure). The desktop's return rebuilds the capture
        // (resumeCapture) and a changed output is followed then. false: stopping.
        const auto followOrSecure=[&](const std::string& reason,bool captureChanged)->bool{
          try{return follow(reason,captureChanged);}
          catch(const std::exception&){if(!secureDesktopInsteadOfEnd(secureDesktop,interactiveDesktopAvailable(),ownSessionUnlocked(),Clock::now()))throw;}
          return true;
        };
        while (!streamStop_ && !stopped_) {
          const auto iteration = Clock::now();
          stall.tickWait=stall.waitBegan==Clock::time_point{}?0:std::chrono::duration<double,std::milli>(iteration-stall.waitBegan).count();
          const auto priorTick=std::exchange(stall.lastTick,iteration);
          failureReason="capture_failed";captureStage=6;
          if(secureDesktop.active()||!captureSlot){
            const auto step=secureDesktop.step(interactiveDesktopAvailable(),ownSessionUnlocked(),iteration);
            if(step==SecureDesktopStep::end){secureRecord(secureDesktop.endedRecord());throw std::runtime_error(secureDesktopUnavailable);}
            if(step==SecureDesktopStep::resume){secureRecord(secureDesktop.resumedRecord());secureTeardown();}
            // A capture that could not be made yet (the desktop flipped again) leaves the notice showing.
            if(step!=SecureDesktopStep::notice&&!resumeCapture())(void)secureDesktop.step(false,true,iteration);
            if(secureDesktop.active()){if(const auto wait=secureFill(iteration);wait.count()>0)std::this_thread::sleep_for(wait);loopStats.skipped(secureTickKind,Clock::now()-iteration);continue;}
          }
          try{topology->verify();}catch(const std::exception& error){if(!followOrSecure(error.what(),false))break;continue;}
          // background-video-v1 (background_video.hpp): while the client's view is hidden, one tick a second
          // captures and encodes, at an idle screen's pace; the others only wait, so a return is seen at once.
          if(!backgroundPace.due(streamBackground_.load(),Clock::now())){std::this_thread::sleep_for(BackgroundPace::idleWait);loopStats.skipped(CaptureLoopStats::Skip::background,Clock::now()-iteration);continue;}
          // capture_wgc_retry.hpp: still on GDI. A WGC capture of the same output is tried aside; only one that works
          // replaces it (same picture, so no IDR; an encoder on another device takes its bytes).
          if(wgcRetry.due(iteration)){
            bool wgc=false;
            try{std::optional<Capture> trial;trial.emplace(width,height,current,std::shared_ptr<ID3D11Device>{});wgc=std::string_view(trial->backend())!="gdi";}catch(...){ }
            if(wgc){
              captureSlot.reset();captureSlot.emplace(width,height,current,std::shared_ptr<ID3D11Device>{});
              if(cursorSeparated)capture.composeCursor(false);
              capture.observeReadback(observability_.enabled());raiseCaptureGpu();armGpu();
            }
            if(onGdi())wgcRetry.failed(Clock::now());else noteCapture();
          }
          const auto captureBegan = Clock::now();
          // The client wants tiles now (opted in, not paused by 게임 마우스) and the
          // capture shows the announced source at its own size (no follow to another one).
          // Decided before frame(): tiles read the CPU picture (gpu-capture-v1).
          const bool tilesWanted=tilesAllowed&&!tilesRetire&&losslessRequested(session)&&!tileMotion.resting();
          capture.gpuOutput(gpuPath.tick(tilesWanted,encoder.textureDevice()&&encoder.textureDevice()==capture.gpuDevice()));
          // Injections reported before this point precede this frame's capture.
          inputLatency_.beginCapture(hostMonotonicUs());
          captureStage=7;const std::vector<uint8_t>* read=nullptr;
          // A frame of another size, or a WGC error (its item may close while the mode changes): rebuild on the output as it is now.
          try{read=&capture.frame();}
          catch(const CaptureGeometryChanged& error){if(!followOrSecure(error.what(),true))break;continue;}
          catch(const std::runtime_error& error){
            // A secure desktop of this unlocked session (a UAC prompt; a WGC error of the same switch counts):
            // the notice instead of the end of the stream (secure_desktop_notice.hpp).
            if((std::string_view(error.what())==secureDesktopUnavailable||!interactiveDesktopAvailable())&&ownSessionUnlocked()&&secureDesktop.step(false,true,Clock::now())==SecureDesktopStep::notice){
              if(const auto wait=secureFill(Clock::now());wait.count()>0)std::this_thread::sleep_for(wait);loopStats.skipped(secureTickKind,Clock::now()-iteration);continue;}
            if(!followable||!captureMayFollow(error.what()))throw;if(!followOrSecure(error.what(),true))break;continue;}
          // input-latency-v1: the arrival of the newest WGC frame this tick took (guest vs loop split).
          inputLatency_.arrived(capture.lastArrivedUs());
          if(const auto gpuFailure=capture.takeGpuFailure())gpuPath.failed(*gpuFailure);
          // On a GPU tick the picture is the capture's texture and `frame` is stale.
          const auto* gpuPicture=capture.gpuPicture();const EncoderPicture encoderInput=capture.encoderPicture();
          const auto& frame=*read; if(capture.frameUpdated()){captured++;if(stall.lastFresh!=Clock::time_point{})stall.captureGap=std::max(stall.captureGap,std::chrono::duration<double,std::milli>(iteration-stall.lastFresh).count());stall.lastFresh=iteration;}
          const auto encodeBegan = Clock::now();
          const auto pts = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - beginning).count();failureReason="encoder_failed";captureStage=8;
          // Auto: a live CBR target change on this encoder (no IDR); refinement
          // budget and the tile share follow it.
          if(rate.adaptive){
            if(const int wanted=requestedBitrate_.exchange(0)){
              const int value=std::clamp(wanted,floorBitrate,rate.maximum);
              if(value!=applied&&encoder.setBitrate(value)){applied=value;autoBitrate_=value;encodePolicy.retarget(FrameRefinement::forCbr(value,toldFps,pacedFps));++stall.steps;stall.targetMinKbps=stall.targetMinKbps?std::min(stall.targetMinKbps,value/1000):value/1000;}
            }
            shareTiles(0);  // a still screen frees the share again
          }
          // host-resume-v1: records wait for the IDR asked for with it, then leave again.
          if(cursorResend_.exchange(false)&&cursorChannel)cursorChannel->pictureRestart();
          // The broker channel's send queue dropped video (stream.keyframe):
          // this tick submits a frame and the encoder codes it as an IDR.
          const bool keyFrame=keyFrameRequested_.exchange(false);if(keyFrame){encoder.requestKeyFrame();++stall.keyRequests;}
          // udp-media-v1 LOSS: frames after the client's last good one never reached its
          // decoder. This tick's frame references only that one or older (reference
          // invalidation) or is an IDR, and is marked as the answer.
          if(const uint64_t lost=recoverRequested_.exchange(0)){answerLoss=true;++stall.lossAnswers;if(keyFrame||!encoder.recover(lost-1)){if(!keyFrame)encoder.requestKeyFrame();++stall.lossKeys;}tilesLost();}
          const bool force=keyFrame||answerLoss;
          // tiles-resync-v1: the client's tiles are poisoned and it asked for them
          // again. A new source numbers its packets from 1, which restarts the
          // client's compositor, and assumes no tile there (true once it restarted).
          if(const auto resync=losslessResync(session);resync!=losslessResyncSeen){losslessResyncSeen=resync;endLossless();}
          // Tiles always describe the unscaled source (also when the encoded
          // video is downscaled); a capture without that view (scaled GDI) or a
          // source beyond the tile limits keeps plain video.
          if(!lossless&&tilesWanted&&capture.composedWidth()==sourceWidth&&capture.composedHeight()==sourceHeight&&multitap::lossless::validFrame(uint32_t(sourceWidth),uint32_t(sourceHeight))){
            auto settings=LosslessSettings::forBitrate(applied);
            // Auto: tiles and video share the adaptive target (read every tick).
            if(rate.adaptive){settings=LosslessSettings::forTargetRate([&tileShare]{return tileShare.load();});settings.minimumRateBytesPerSecond=62500;settings.linkBytesPerSecond=[&applied]{return size_t(std::max(applied,0))/8;};}
            settings.moves=losslessMoves(session);
            // The encoder's picture (width x height) anchors the tiles (lossless_tile_source.hpp).
            lossless=std::make_unique<LosslessTileSource>(uint32_t(sourceWidth),uint32_t(sourceHeight),settings,uint32_t(width),uint32_t(height),losslessAfter(session));losslessHelper=std::make_unique<ParallelWork>();losslessRetired=false;
            // rest-resync-v1: a new source sends its first packet two or three ticks later. Those ticks come at the
            // full rate, also where the loop rested (still_repaint.hpp) and no input woke it.
            stillRepaint.wake(iteration);}
          bool submitted=false,changedTick=false,sentMore=false;  // sentMore: more than an unchanged picture's once-a-second refresh
          // Tile packet (pts T-1) strictly before this tick's video (pts T). No
          // longer wanted: one packet drops every tile with this tick's video.
          std::vector<Frame> outputs;std::optional<LosslessTick> tiled;
          const auto collect=[&]{encoder.encode(encoderInput,uint64_t(pts),[&](Frame output){outputs.push_back(std::move(output));});};
          // The capture's device can go away between its frame and what is read of it here: the tiles, or the picture of a
          // GPU encoder that failed with it (withCaptureDevice). Followed like a frame() that failed.
          try{
          // A GPU tick never has tiles wanted; it can only retire them.
          if(lossless)lossless->moves(losslessMoves(session));
          // tiles-hold-v1: until the key frame the media path asks for next is coded: the stream goes on UDP with it.
          if(tilesHoldRequested_.exchange(false)&&lossless)lossless->hold(tileHoldUs);
          if(lossless&&!gpuPicture)tiled=losslessStreamTick(*lossless,losslessRetired,tilesWanted,*losslessHelper,composed,encodePolicy,frame,uint64_t(pts),collect,force);
          else if(lossless)tiled=losslessRetireTick(*lossless,losslessRetired,[&](bool forced){return encodePolicy.prepareChanged(capture.gpuPictureChanged(),uint64_t(pts),forced);},uint64_t(pts),collect,force);
          if(keyFrame&&lossless)lossless->release();
          if(!lossless||losslessRetired)tilesRetire=false;
          if(tiled){
            losslessMs+=tiled->tileMs;submitted=tiled->decision.submit;changedTick=tiled->decision.contentChanged;sentMore=tiled->payload.has_value()||(submitted&&(!tiled->decision.refresh||tiled->decision.forced));
            inputLatency_.submitted(uint64_t(pts),tiled->decision.contentChanged);
            if(tiled->payload){losslessBytes+=tiled->payload->size();++losslessPackets;enqueue({false,mediaPacket(1,uint64_t(pts)-1,*tiled->payload,false)});}
            for(auto& output:outputs)emit(std::move(output));
          }else{const auto decision=gpuPicture?encodePolicy.prepareChanged(capture.gpuPictureChanged(),uint64_t(pts),force):encodePolicy.prepare(frame,uint64_t(pts),force);submitted=decision.submit;changedTick=decision.contentChanged;sentMore=submitted&&(!decision.refresh||decision.forced);inputLatency_.submitted(uint64_t(pts),decision.contentChanged);if(decision.submit)encoder.encode(encoderInput, uint64_t(pts), emit);}
          }catch(const std::runtime_error& error){
            if(!followable||!captureMayFollow(error.what()))throw;
            failureReason="capture_failed";captureStage=7;if(!followOrSecure(error.what(),true))break;continue;}
          if(submitted||capture.frameUpdated())lastWork=iteration;
          if(submitted&&changedTick)arrival.changed(uint64_t(pts),pacedFps);
          // motion-rest-v1: this tick for the tiles' rest. The share is measured only where the tiles compared the
          // picture (a CPU tick that wanted them); a pane scrolled as a move keeps them.
          {
            std::optional<double> share;bool moved=false;
            if(tiled&&lossless&&tilesWanted&&!gpuPicture){share=lossless->changedShare();moved=lossless->stats().moves!=tileMovesSeen;tileMovesSeen=lossless->stats().moves;}
            const auto change=tileMotion.tick(uint64_t(pts),changedTick,share,moved);
            if(change==TileMotion::Change::began&&scaler)scaler->freshWork();
            if(const auto value=tileMotion.record(change,uint64_t(pts)))try{if(captureDiagnostic_)captureDiagnostic_(tileMotionRecordStage,*value);}catch(...){ }
          }
          if(changedTick&&priorTick!=Clock::time_point{})stall.changeLate=std::max(stall.changeLate,std::chrono::duration<double,std::milli>(encodeBegan-priorTick).count());
          // cursor-v1: the cursor this frame() read, after this tick's video.
          // An unrepresentable cursor is composed from the next frame on.
          if (cursorChannel) {
            const auto& seen = capture.cursorSample();
            cursorChannel->composeRequested(cursorCompose_.wanted());
            cursorChannel->observe({seen.known, seen.flags, seen.handle, seen.position}, cursorInput_.read(), hostMonotonicUs(),
                                   [&](const std::vector<uint8_t>& record) { enqueue({false, mediaPacket(cursor::mediaKind, uint64_t(pts), record)}); });
            capture.composeCursor(cursorChannel->composeFallback());
          }
          if (local_ && pointerAsk.due(hostMonotonicUs())) text("{\"type\":\"worker.pointer.absent\",\"sessionId\":" + jsonQuote(session) + '}');
          const auto now = Clock::now(); const double seconds = std::chrono::duration<double>(now - measured).count();
          const double encodeMs = std::chrono::duration<double,std::milli>(now-encodeBegan).count();
          if(observability_.enabled())readback.observe(capture.lastReadbackMs());
          metrics.observe({std::chrono::duration<double,std::milli>(captureBegan-iteration).count(),capture.lastCaptureMs(),capture.lastConvertMs(),encodeMs});
          if(stall.gapTick){stall.gapTick=false;stall.wait=stall.tickWait;stall.capture=capture.lastCaptureMs();stall.convert=capture.lastConvertMs();stall.encode=encodeMs;}
          // still-repaint-v1: whether a desktop drawn again and again without changing may be read less often.
          // Only a capture that says when a new frame came (the GDI fallback reads the screen on every tick).
          if (gpuPicture || !capture.frameEvent()) stillRepaint.wake(iteration);
          else stillRepaint.tick(iteration, capture.frameUpdated(), changedTick || sentMore, capture.lastCaptureMs() + capture.lastConvertMs() + encodeMs);
          // stream-size-v1: this tick's work; capture is source-sized, convert +
          // encode follow the picture's pixels.
          if (scaler) { scaleWindow.busyMs += capture.lastCaptureMs() + capture.lastConvertMs() + encodeMs; if (capture.frameUpdated()) ++scaleWindow.captured; if (submitted) { ++scaleWindow.frames; if (!gpuPicture) ++scaleWindow.cpuFrames; scaleWindow.fixedMs += capture.lastCaptureMs(); scaleWindow.scalableMs += capture.lastConvertMs() + encodeMs; } }
          if (seconds >= 1.0) {
            std::ostringstream stats;
            stats << std::fixed << std::setprecision(2) << "{\"type\":\"stream.stats\",\"capturedFps\":" << double(captured) / seconds << ",\"encodedFps\":" << double(encoded) / seconds << ",\"bitrateKbps\":" << double(bytes) * 8 / seconds / 1000 << ",\"measuredMs\":" << seconds*1000 << epochFields;
            // The encoder's current CBR target (bitrateKbps above is its measured output).
            stats << ",\"bitrateTarget\":" << applied << ",\"bitrateMode\":" << (rate.adaptive ? "\"auto\",\"bitrateMax\":" + std::to_string(rate.maximum) : std::string("\"fixed\""));
            // Active H.264 backend ("x264" | "mft"; it changes on an x264 fallback). Relay/client pass or ignore it.
            stats << ",\"encoder\":\"" << encoder.backendName() << '"';
            stats << ",\"encoderInfo\":" << encoderDiagnosticJson(encoderDiagnostic(encoder.backendName(),encoder.hardwareInfo(),encoder.fallbackCode()));
            metrics.writeJson(stats);
            // audio-stats-v1: this window's capture -> handed-on time per audio packet.
            stats << audioCapture_.takeJson();
            // virtual-speaker-v1: whether Windows has an output that is heard here (a silent desktop sends no sound, as one without any).
            if (audioRequested) stats << soundOutputs_.statsField();
            // input-latency-v1 sessions: host share of recently tagged inputs
            // (injection -> capture tick, capture tick -> encoder output).
            stats << inputLatency_.frameTimingJson(hostMonotonicUs());
            // Only with tiles active (an opted-in client): observational, outside bitrateKbps.
            // mismatches: tiles whose capture BGRA was not the encoder's picture since the source began (0 when consistent).
            if(lossless&&!losslessRetired)stats<<",\"lossless\":{\"protocol\":\"tiles-v1\",\"presentTiles\":"<<lossless->presentTiles()<<",\"packets\":"<<losslessPackets<<",\"kbps\":"<<double(losslessBytes)*8/seconds/1000<<",\"tileMs\":"<<losslessMs<<",\"mismatches\":"<<lossless->stats().mismatchTiles<<",\"moves\":"<<lossless->stats().moves<<",\"rebases\":"<<lossless->stats().rebases<<",\"lostTiles\":"<<lossless->stats().lostTiles<<",\"forgets\":"<<lossless->stats().forgets<<'}';
            // Only in a separated session: records sent and ticks composed as
            // fallback; with cursor-echo-v1 also the echoed positions.
            if(cursorChannel){const auto counted=cursorChannel->takeCounters();stats<<",\"cursor\":{\"protocol\":\"cursor-v1\",\"shapes\":"<<counted.shapes<<",\"states\":"<<counted.states<<",\"warps\":"<<counted.warps<<",\"composed\":"<<counted.composed;if(cursorEcho)stats<<",\"echoes\":"<<counted.echoes;stats<<'}';}
            // stream-size-v1: the picture's scale of the source (per mille) and why.
            if(scaler)stats<<",\"encodeScale\":"<<scaler->scalePermille()<<",\"encodeLimit\":\""<<encodeLimitName(scaler->reason())<<'"';
            // The rate capture paces at now (below fpsTarget of stream.info only for a software encoder's overload).
            stats<<",\"fpsTarget\":"<<1000000/std::max<int64_t>(1,period.count());
            // The capture backend now ("gdi" | "wgc-d3d11" | "wgc-warp"; a rebuild may change it) and, for WGC, whether
            // every session took the 1 ms MinUpdateInterval (capture_session_interval.hpp). Clients before it ignore both.
            stats<<",\"captureBackend\":\""<<capture.backend()<<'"';if(std::string_view(capture.backend())!="gdi")stats<<",\"captureMinInterval\":"<<(capture.minUpdateIntervalSet()?"true":"false");
            {const auto ms=[](double value){return int64_t(std::lround(std::clamp(value,0.0,600000.0)));};
              stats<<",\"stall\":{\"encodeGapMs\":"<<ms(stall.encodeGap)<<",\"captureGapMs\":"<<ms(stall.captureGap)<<",\"waitMs\":"<<ms(stall.wait)<<",\"captureMs\":"<<ms(stall.capture)<<",\"convertMs\":"<<ms(stall.convert)<<",\"encodeMs\":"<<ms(stall.encode)
                <<",\"keyFrames\":"<<stall.keyFrames<<",\"keyRequests\":"<<stall.keyRequests<<",\"bitrateSteps\":"<<stall.steps<<",\"changeLateMs\":"<<ms(stall.changeLate)
                <<loopStats.takeJson(local_&&!bridge_?std::optional<uint64_t>(pipeWriteMax_.take()):std::nullopt);
              if(stall.targetMinKbps)stats<<",\"targetMinKbps\":"<<stall.targetMinKbps;
              // udp-media-v1 LOSS answered by the encoder, and how many of those answers were IDRs (no reference
              // recovery: the encoder cannot, or the client's last good frame left its references). Only when there were any.
              if(stall.lossAnswers)stats<<",\"lossAnswers\":"<<stall.lossAnswers<<",\"lossKeys\":"<<stall.lossKeys;
              stats<<'}';
              stall.encodeGap=stall.captureGap=stall.wait=stall.capture=stall.convert=stall.encode=stall.changeLate=0;stall.keyFrames=stall.keyRequests=stall.steps=stall.lossAnswers=stall.lossKeys=0;stall.targetMinKbps=0;}
            stats << '}'; text(observedWorkerStats(stats.str(),readback.take()));
            captured = encoded = bytes = 0; losslessBytes = losslessPackets = 0; losslessMs = 0; metrics.reset(); measured = now;
            // stream-size-v1: a measured overload (or headroom) restarts the
            // encoder at another scale of the same source within this epoch: a
            // new stream.info, then an IDR. At most every few seconds.
            if(scaler){const bool learnedOnGdi=onGdi();const auto keepScale=[&]{auto memory=scaler->memory();memory.gdi=learnedOnGdi;rememberScale(session,memory);};scaleWindow.seconds=seconds;auto candidate=*scaler;const bool rescale=candidate.observe(scaleWindow,clientDecodeReport(),now,!hardwareEncoderBackend(encoder.backend()),encoder.captureFps());scaleWindow={};
              if(rescale){
                const auto picture=candidate.size();
                const StreamMemoryShape currentMemory{uint32_t(sourceWidth),uint32_t(sourceHeight),uint32_t(width),uint32_t(height),true},nextMemory{uint32_t(sourceWidth),uint32_t(sourceHeight),uint32_t(picture.first),uint32_t(picture.second),true};
                const auto growth=streamMemoryGrowthRequiresAdmission(currentMemory,nextMemory);bool memoryAdmitted=growth.has_value();
                if(memoryAdmitted&&*growth)try{validateStreamMemory({&nextMemory,1});}
                catch(const std::exception& error){const std::string_view reason(error.what());if(reason=="frame_memory_insufficient"||reason=="frame_memory_unavailable"||reason=="frame_layout_unsupported")memoryAdmitted=false;else throw;}
                // An unadmitted candidate changes neither controller, metadata,
                // workspace nor the current live Capture/Encoder owners.
                // A checked nonincreasing forecast can downscale under memory
                // pressure. Existing allocation checks still run after teardown;
                // no guessed reclaimed bytes are added to the system budget.
                if(memoryAdmitted){
                encoderSlot.reset();captureDevices_.keep(captureSlot->sharedDevice());captureSlot.reset();width=picture.first;height=picture.second;
                failureReason="capture_failed";captureStage=3;{auto kept=captureDevices_.take();captureSlot.emplace(width,height,current,kept);retryWgcStart(current,std::move(kept));}if(cursorSeparated)capture.composeCursor(false);capture.observeReadback(observability_.enabled());raiseCaptureGpu();
                floorBitrate=std::min(adaptiveBitrateFloor(width,height,pathRate?pathRate->lowest():fps),rate.maximum);if(rate.adaptive){applied=std::clamp(applied,floorBitrate,rate.maximum);autoBitrate_=applied;}
                failureReason="encoder_failed";captureStage=4;encoderSlot.emplace(width,height,fps,applied,EncoderTuning{},EncoderBackend::automatic,capture.adapterLuid(),capture.gpuDevice());
                if(local_)try{encoder.setOutputObserver(observeEncoderOutput);encoder.setGpuRetryObserver(observeGpuRetry);encoder.setPaceObserver(observePace);}catch(...){ }
                armGpu();
                followPath();
                policySlot.emplace(size_t(width)*height*3/2,FrameRefinement::forCbr(applied,pacedFps));
                // Tiles describe the source; the client's new decoder starts without them.
                endLossless();
                *scaler=std::move(candidate);keepScale();
                // cursor-v1: the client's new decoder knows no shape or state (cursor_channel.hpp).
                if(cursorChannel)cursorChannel->pictureRestart();
                announce();
                }
              }else *scaler=std::move(candidate);
              // A software encoder's rate step (no new encoder): the pacing follows it.
              if(1000000/scaler->fps()!=period.count())keepScale();}
          }
          // A newly composed WGC frame starts the next tick at once (and the
          // schedule continues one period after it) instead of waiting for the
          // fixed tick; never sooner than the frame-rate cap after the last
          // tick that captured or submitted a frame (idle ticks do not count).
          // The slowest of what the Host or the client can do (the scaler), what this encoder takes, and what the
          // target carries (pathRate). The encoder is told, so each frame's share of the target follows.
          // The encoder's own rate is not fixed (a CPU encoder takes 60 at most, and the GPU's may come back), so it is asked every time.
          { const int top = std::max(1, std::min(scaler ? scaler->fps() : fps, encoder.captureFps()));
            const int paced = pathRate ? std::min(top, pathRate->decide(uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(now - beginning).count()), applied, width, height, top)) : top;
            // Told the rate this desktop has shown when that is lower (arrival_frame_rate.hpp): only an encoder that
            // follows its pacing (pathRate), so any other keeps budgeting as it did.
            const int told = pathRate ? arrival.rate(paced) : paced;
            if (paced != pacedFps || told != toldFps) { pacedFps = paced; toldFps = told; encoder.setFrameRate(told); encodePolicy.retarget(FrameRefinement::forCbr(applied, told, paced)); }
            if (pathRate) if (const auto value = arrival.record(told, paced)) try { if (captureDiagnostic_) captureDiagnostic_(arrivalRateRecordStage, *value); } catch (...) { } }
          period = std::chrono::microseconds(1000000 / pacedFps);
          next += period; if (next < now) next = now;
          stall.waitBegan = Clock::now(); loopStats.tail(stall.waitBegan - now);
          const HANDLE frameEvent = capture.frameEvent();
          HANDLE wakeEvents[2]; DWORD wakeCount = 0; if (frameEvent) wakeEvents[wakeCount++] = frameEvent; if (inputWake_.handle) wakeEvents[wakeCount++] = inputWake_.handle;
          if (const auto inputs = inputWakes_.load(std::memory_order_relaxed); inputs != inputWakesSeen) { inputWakesSeen = inputs; stillRepaint.wake(iteration); }
          // still-repaint-v1: resting, only an input or a request (endRest) starts the next tick before its time. A new
          // frame is taken from the capture and kept unread. A request stored before this loop said that it rests is
          // seen here: a picture asked for, and tiles to start again (rest-resync-v1).
          if (stillRepaint.resting(iteration)) {
            const auto until = StillRepaint::until(iteration, now); captureResting_ = true;
            while (!pictureAsked() && losslessResync(session) == losslessResyncSeen && pacer.wait(until, std::span<const HANDLE>(wakeEvents, wakeCount), Clock::now())) {
              if (inputWakes_.load(std::memory_order_relaxed) != inputWakesSeen || !capture.holdFrames()) break;
              if (Clock::now() >= until) break;
            }
            captureResting_ = false; next = Clock::now();
          }
          else if (pacer.wait(next, std::span<const HANDLE>(wakeEvents, wakeCount), cap.earliest(lastWork, period))) next = Clock::now();
          loopStats.overshoot(pacer.late());
        }
        // The notice leaves before this scope's capture, encoder and threads are torn down.
        }catch(const std::exception& error){failed(error.what());}
      } catch (const CaptureStopped&) { }  // told to stop while its output settled: no failure, nobody waits for a word
      catch (const std::exception& error) { failed(error.what()); }
      streamStop_ = true; sound_.streamEnded(); active_ = false;
    });
  }
  void control(const std::string& bytes,HINTERNET actualMain=nullptr) {
    const Json message = JsonParser::parse(bytes); const auto type = message.get("type").string();
    // Role::secure: the service's answer to this worker's helper request (secure_desktop_service.hpp). Only the
    // service's own user worker reads it, and only its service pipe carries its control messages; an Agent that
    // talks to the broker (the service's, or a standalone one) ignores these types whoever sends them.
    if(type==secure::controlReady||type==secure::controlFailed){if(local_&&!bridge_&&!actualMain)secureAnswer(type,message,!sessionId_.empty()&&message.get("sessionId").string()==sessionId_);return;}
    if(actualMain&&bridge_){const bool consumed=bridge_->mainControl(actualMain,message,GetTickCount64());if(consumed&&type!="host.capabilities.ack")return;}
    // A broker that is restarting ends each stream so first (relay.mjs close()).
    if(type=="session.stop"&&message.get("reason").string()=="server_stopping")brokerStoppingAt_=GetTickCount64();
    if(type=="host.session.stop.status"||(type=="session.stop"&&!std::holds_alternative<std::nullptr_t>(message.get("sessionStopProtocol").value))){
      const auto request=parseSessionStopRequest(message);if(!request||!bridge_)return;
      if(request->status){if(stopBinding_.query(*request)){text(sessionStopPacket(*request,bridge_->stoppedSession(request->session)));announceCapabilities();}return;}
      if(!active_||!stopBinding_.retire(*request,sessionId_))return;
      if(auto input=directInput_.load())input->pause();
      const auto evidence=bridge_->stopSession(request->session);
      stopStream(false); // Clear stale media first; the receipt survives cleanup.
      text(sessionStopPacket(*request,evidence));
      announceCapabilities();return;
    }
    if(type=="host.qemu-console.prepare"||type=="host.qemu-console.cancel"||type=="host.qemu-console.status"||type=="host.qemu-console.renew"){
      if(bridge_)bridge_->qemuConsoleControl(message,[this](bool isText,std::vector<uint8_t> data){enqueue({isText,std::move(data)});});
      if(type=="host.qemu-console.cancel"||type=="host.qemu-console.status"||type=="host.qemu-console.renew")announceCapabilities();
      return;
    }
    if(type=="host.ime.query"){
      if(bridge_)bridge_->imeQuery(message,[late=lateSend_](bool isText,std::vector<uint8_t> data){std::lock_guard lock(late->mutex);if(late->agent)late->agent->enqueue({isText,std::move(data)});});
      return;
    }
    if(type=="host.console.prepare"||type=="host.console.cancel"){
      if(bridge_)bridge_->consoleControl(message,[this](bool isText,std::vector<uint8_t> data){enqueue({isText,std::move(data)});});
      return;
    }
    if (type == "host.display.configure" || type == "host.display.cancel") {
      if (bridge_) {
        bridge_->displayControl(message, [this](bool isText, std::vector<uint8_t> data) { enqueue({isText, std::move(data)}); });
      }
      return;
    }
    if (type == "session.start") { stream(message); return; }
    if (type == "host.heartbeat.ack") {if(brokerStatus_)brokerStatus_->acknowledged(brokerAttempt_.load(),true);return;}
    if (type == "host.capabilities.ack") {signinNegotiated_=message.get("accepted").boolean()&&message.get("signinServiceProtocol").string()=="signin-service-v1";/* Whether streamed sign-in was negotiated (active); the record itself is information, not a failure (the broker does not offer it, so ok:false would mark every connection as failed). */if(const int answer=signinNegotiated_?1:0;capabilityAckRecorded_.exchange(answer)!=answer){++capabilityAckRecords_;recordHostEvent("hostAction",{{"action",291},{"ok",true},{"active",answer},{"changed",bridge_!=nullptr}});}diagnosticSchedule_.Negotiate(message.get("accepted").boolean()&&message.get("diagnosticsProtocol").string()=="host-diagnostics-v1");closingNegotiated_=message.get("accepted").boolean()&&message.get("closingProtocol").string()==hostClosingProtocol;resourcesUptime_=message.get("accepted").boolean()&&message.get("resourcesProtocol").string()==hostResourcesProtocol;if(brokerStatus_){if(message.get("accepted").boolean())brokerStatus_->acknowledged(brokerAttempt_.load(),false);else closeTransport("protocol_rejected");}
      // host-resume-v1: this channel's first ACK offers the stream kept through
      // the last one (or none); a Broker without the protocol ends it.
      if(bridge_){bool stopHeld=false;if(const auto offer=resume_.acknowledged(message.get("accepted").boolean()&&message.get("hostResumeProtocol").string()==hostResumeProtocol,sessionId_,stopHeld))text(*offer);if(stopHeld)stopStream();}
      // host-route-v1: an idle channel that reached the Broker by DNS reconnects through the route.
      if(brokerRoute().offer(message.get("hostRoute").string())&&!routed_&&!active_&&!brokerRoute().current(GetTickCount64()).empty())closeTransport();
      return;}
    // host-resume-v1: the Broker took the kept stream back; it restarts at an IDR.
    // held-end-v1: a kept stream that ended by itself meanwhile is not continued (the Broker had taken it back as
    // running, and the client kept a frozen picture). The Broker hears the stream's own word now and ends the
    // session with its reason; its session.stop then lets go of the rest here. hostAction 300 tells of it.
    if(type=="host.session.resumed"){if(resume_.resumed(message.get("sessionId").string(),sessionId_)&&bridge_){
      if(const auto ended=bridge_->ownEnd(sessionId_)){recordHostEvent("hostAction",{{"action",uint32_t(300)},{"stage",uint32_t(1)},{"ok",false}});text(*ended);}
      else{bridge_->cursorResend();bridge_->keyFrame();bridge_->clipboardResumed();}}return;}
    // channel-resume-v1: whether the current session's client is there (only sent for a session that negotiated it).
    if(type=="session.channels"){if(bridge_&&!sessionId_.empty()&&message.get("sessionId").string()==sessionId_){const auto state=message.get("state").string();if(state=="away")bridge_->peerAway();else if(state=="back")bridge_->peerBack();}return;}
    if(type=="host.diagnostics.request"){diagnosticSchedule_.Request();return;}
    // Rows an accepted report carried count as delivered; rows still waiting ask for the next report after 5 s instead of 30 s.
    if(type=="host.diagnostics.ack"){if(bridge_&&bridge_->diagnosticsAcknowledged(message.get("accepted").boolean()))diagnosticSchedule_.Request();return;}
    if(type=="host.thumbnail.request"){thumbnailRequest(message);return;}
    if(type=="host.update.start"){if(updater_)updater_->start(message);return;}
    if(type=="host.update.hello.ack"||type=="host.update.status.ack"){if(updater_)updater_->acknowledged(message);return;}
    if(type=="host.power.request"){if(power_)power_->request(message);return;}
    // wake-relay-v1: only a broker that read this Host's relay networks asks.
    if(type=="host.wake.ready"){if(power_)power_->ready();return;}
    if(type=="host.wake.request"){if(power_)power_->wake(message);return;}
    if(type=="host.awake.set"){if(power_)power_->awake(message);return;}
    if (type == "stream.resize" && bridge_) {
      if (!active_) return;
      if(auto input=directInput_.load())input->pause();
      if(auto leg=udpProbe_.load())leg->pauseInputs();
      { std::lock_guard lock(queueMutex_); queue_.dropMedia(); }
      bridge_->control(message);return;
    }
    if(bridge_&&active_&&(type=="host.signin.authority.query"||type=="stream.phase.decoded"||type=="input.phase")){if(message.get("sessionId").string()==sessionId_)bridge_->control(message);return;}
    if (!active_) return;
    const auto id = message.get("sessionId").string(); if (!id.empty() && id != sessionId_) return;
    if(type=="input.direct"){
      const auto sequence=inputLatencyInteger(message.get("sequence"),1,UINT32_MAX);const auto& value=message.get("input");const auto inputType=value.get("type").string();
      if(!bridge_||id!=sessionId_||message.get("protocol").string()!="udp-direct-v1"||!sequence||(inputType!="input"&&inputType!="input.reset"&&inputType!="input.fence"))return;
      const auto body=jsonObject(value);if(body.size()>8192)return;const DirectInputItem item{uint32_t(*sequence),body,hostMonotonicUs()};
      if(const auto input=directInput_.load())input->submit(true,item);else directInput(item);return;
    }
    if(type=="input"||type=="input.reset"||type=="cursor.compose"||type=="cursor.echo"||type=="caret.watch"||type=="display.scale"||type=="stream.resize"||type=="session.stop"||type=="session.ended")if(auto input=directInput_.load())input->pause();
    if(type=="stream.tracks.ready"){if(auto input=trackInput_.load())input->acknowledge(message);return;}
    if (type == "input.reset") { if (bridge_) bridge_->control(message); else { input_.reset(); systemButtons_.clear(); } }
    else if (type == "session.stop" || type == "session.ended") { caretEnd(); cursorEchoEnd(); backgroundEnd(); edgeEnd(); stopStream(); report(L"서버 연결됨 · 원격 접속 대기"); }
    else if (type == "input") {
      // input-latency-v1 adds nothing to the injected event: the same message is
      // applied in the same order. Service: a sampled input carries its receipt
      // time to the worker. Worker: the report follows the injection call.
      if (bridge_) { if (const auto stamped = inputLatency_.stamp(message, hostMonotonicUs())) bridge_->control(*stamped); else bridge_->control(message); }
      else if(auto input=trackInput_.load()){
        // System input on independent outputs (system_input.hpp): the service keeps the client's event and asks
        // this worker only to PLACE it. The track plan admits it exactly as it would before injecting (session,
        // topology, the output and its epoch, the client's acknowledgement) and answers with the desktop pixel of
        // its position, or with a refusal. Nothing is injected here, and the answer is written under the plan's
        // lock, so it is ordered with every change of the outputs.
        if(const auto asked=systemInputAsked(message)){
          systemInputNow_=true;
          if(sysinput::answerTrackInput(input.get(),message,*asked,sessionId_,[this](const std::string& answer){try{text(answer);}catch(...){ }})){input_.injectedElsewhere(message);wakeCapture();}
        }else systemInputNow_=false,input->apply(message,[this](const Json& converted){if(input_.apply(converted))wakeCapture();});
      }
      // Asked to place an input while no track plan runs (it just ended): refused, so the service drops it.
      else if(const auto asked=systemInputAsked(message)){systemInputNow_=true;(void)sysinput::answerTrackInput(nullptr,message,*asked,sessionId_,[this](const std::string& answer){try{text(answer);}catch(...){ }});}
      else {
        // text-input-v1 text never moves the pointer and is never sampled;
        // touch-input-v1 frames neither (Windows draws no cursor for touch).
        // pen-input-v1 frames are not sampled either, but Windows brings its
        // pointer to the pen, so their place is marked like a movement's.
        const auto event = message.get("event").string();
        const bool textEvent = event == "text", touchEvent = event == "touch", penEvent = event == "pen";
        // System input: the service already wrote this input to its SYSTEM injector (the marker); nothing is
        // injected here, the same grants decide whether it counts as injected.
        const auto* marker = std::get_if<bool>(&message.get(sysinput::workerMarker).value);
        const bool viaSystem = local_ && marker && *marker;
        systemInputNow_ = viaSystem;
        // edge-grab-v1: words about a finger, no input of their own. A finger the SYSTEM injector has stays what it is.
        if (event == "edge" || event == "edgeTake") { if (!viaSystem) edgeWord(message, event == "edgeTake"); return; }
        if (viaSystem) input_.injectedElsewhere(message);
        // One pressed there is let go of here where that injector is gone by then.
        if (const auto* down = event == "button" ? std::get_if<bool>(&message.get("down").value) : nullptr) { const auto button = message.get("button").string(); if (!*down) systemButtons_.erase(button); else if (viaSystem) systemButtons_.insert(button); }
        const bool injected = viaSystem ? (textEvent ? textInput_.load() : touchEvent ? touchInput_.load() : penEvent ? penInput_.load() : (event != "moveRelative" || relativeMouse_))
          : textEvent ? textInput_ && input_.text(message) : touchEvent ? touchInput_ && input_.touch(message) : penEvent ? penInput_ && input_.pen(message) : (event != "moveRelative" || relativeMouse_) && input_.apply(message);
        if (injected) wakeCapture();
        if (injected && !textEvent) markCursorInput(message);
        // input-latency-v1: only an input that can change the picture by itself
        // names a frame (no key release or modifier; under cursor-v1 a move only
        // while a button is held, i.e. a drag).
        const bool frameCandidate = inputFrameCandidate(message, cursorSeparated_, viaSystem ? !systemButtons_.empty() : input_.buttonHeld());
        if (local_) if (const auto report = inputLatency_.injected(message, injected, hostMonotonicUs(), frameCandidate)) text(*report);
      }
    }
    // The ping also tells the UDP path that the client's network works (udp_path_pause.hpp): it comes every
    // second whatever arrives, where stream.feedback comes only while media does.
    else if (type == "ping") { if (const auto leg = udpProbe_.load()) leg->pingHeard(); const auto nonce = message.get("id").string(); if (nonce.size() <= 128) { if (losslessTilesOptIn(nonce)) requestLossless(true, losslessTilesMoves(nonce), losslessTilesResync(nonce), losslessTilesKeep(nonce)); else if (losslessTilesPause(nonce)) requestLossless(false); text("{\"type\":\"pong\",\"id\":" + jsonQuote(nonce) + '}'); } }
    else if (type == "stream.lossless") { if (!bridge_ && message.get("protocol").string() == "tiles-v1") { const auto* on = std::get_if<bool>(&message.get("on").value); const auto* moves = std::get_if<bool>(&message.get("moves").value); const auto* resync = std::get_if<bool>(&message.get("resync").value); const auto* keep = std::get_if<bool>(&message.get("keep").value); requestLossless(!on || *on, moves && *moves, resync && *resync, keep && *keep); } }
    // display-scale-v1: the worker owning the output applies it (service.hpp).
    else if (type == "display.scale") { if (bridge_) bridge_->control(message); }
    // caret-v1: the service hands it to the worker, which owns the user session.
    else if (type == "caret.watch") {
      if (bridge_) bridge_->control(message);
      else if (caretGranted_) if (const auto on = caretWatchRequest(message)) { caretWanted_ = *on; caret_.watch(*on); }
    }
    // cursor-echo-v1: likewise; the worker's capture polls while asked.
    else if (type == "cursor.echo") {
      if (bridge_) bridge_->control(message);
      else if (cursorEchoGranted_) if (const auto on = cursor::echoRequest(message)) setCursorEcho(*on);
    }
    // cursor-compose-v1: likewise; the worker's capture composes while asked.
    else if (type == "cursor.compose") {
      if (bridge_) bridge_->control(message);
      else if (const auto on = cursor::composeRequest(message)) cursorCompose_.set(*on);
    }
    // background-video-v1: likewise; the worker's capture takes one picture a second while hidden, and the first
    // picture after it is an IDR (the client may have dropped its decoder's surface meanwhile).
    // gamepad-v1: the service's own virtual controllers (gamepad_device.hpp); a worker has nothing to do with them.
    else if (type == "gamepad.state" || type == "gamepad.remove") { if (bridge_) bridge_->control(message); }
    // pointer-hold-v1: likewise the service's own (pointer_hold.hpp).
    else if (type == "pointer.hold") { if (bridge_) bridge_->control(message); }
    else if (type == "stream.background") {
      if (bridge_) bridge_->control(message);
      else if (backgroundGranted_ && (message.get("sessionId").string().empty() || message.get("sessionId").string() == sessionId_))
        if (const auto on = backgroundRequest(message)) { if (streamBackground_.exchange(*on) && !*on) { keyFrameRequested_ = true; endRest(); } }
    }
    // stream-size-v1: the client's decoder load; the service hands it to the
    // worker, whose capture thread reads the latest report.
    else if (type == "stream.decoder") {
      if (bridge_) bridge_->control(message);
      else if (const auto report = streamDecoderReport(message)) { clientDecoderAt_ = GetTickCount64(); clientDecoder_ = *report; }
    }
    // Adaptive bitrate: client arrivals (via the relay) feed the socket owner's
    // controller; its target reaches the encoder owner as stream.bitrate.
    else if (type == "stream.feedback") { if (bridge_ || !local_) adaptive_.feedback(message); if (const auto leg = udpProbe_.load()) leg->wssHeard(); }
    else if (type == "stream.bitrate") {
      const double value = message.get("bitrate").number(-1);
      if (!bridge_ && value >= encoderMinimumBitrate && value <= encoderMaximumBitrate && std::floor(value) == value) requestedBitrate_ = int(value);
    }
    // bitrate-adaptive-tracks-v1: each output's share from the service (track_bitrate.hpp).
    else if (type == "stream.tracks.bitrate") { if (!bridge_ && message.get("sessionId").string() == sessionId_) if (auto rates = trackBitrateCommand(message)) { std::lock_guard lock(trackRateMutex_); trackRates_ = std::move(rates); } }
    else if (type == "worker.tracks.repair" && local_ && !bridge_ && message.get("sessionId").string()==sessionId_) {
      if(const auto repair=TrackRepair::parse(message)){
        std::lock_guard lock(trackRateMutex_);
        repair->mergeInto(trackRepairs_[repair->track]);
      }
    }
    // The service's send queue dropped video of this session (service.hpp
    // forwards it to the worker): the capture loop codes its next frame as an IDR.
    else if (type == "stream.keyframe") { if (bridge_) bridge_->keyFrame(); else { if (const auto* resend = std::get_if<bool>(&message.get("cursor").value); resend && *resend) cursorResend_ = true; keyFrameRequested_ = true; endRest(); } }
    // tiles-hold-v1, the same way.
    else if (type == "stream.tiles.hold") { if (!bridge_) tilesHoldRequested_ = true; }
    // udp-media-v1 LOSS, from the service (service.hpp) to the worker's capture loop only.
    else if (type == "stream.recover") {
      const double pts = message.get("pts").number(-1), tiles = message.get("tiles").number(0);
      if (!bridge_ && pts >= 0 && pts < 9007199254740991.0 && std::floor(pts) == pts) {
        // tiles-keep-v1: first, so the tick that answers the LOSS sees both.
        if (tiles >= 1 && tiles <= 4294967295.0 && std::floor(tiles) == tiles) requestTilesLost(uint32_t(tiles));
        requestRecover(uint64_t(pts)); endRest();
      }
    }
    // udp-media-v1: for the current stream, on the same active and session checks.
    else if (type == "udp.grant") { if (bridge_) udpGrant(message, bytes.size()); }
    else if (type == "udp.key") { if (bridge_) udpKey(message); }
    else if (type == "udp.peer") { if (message.get("sessionId").string()==sessionId_) if(const auto leg=udpProbe_.load())leg->peer(message); }
  }
  // The Session0 diagnostics snapshot (measured 3.5 ms p50, 76 ms max on a
  // GPU-less VM) used to run on this send thread, holding every queued video
  // and audio packet meanwhile. It now runs on its own thread, one at a time;
  // its report is queued like any text. Send thread only; joinDiagnostics()
  // once the send thread has ended.
  std::thread diagnosticsCollector_; std::atomic<bool> diagnosticsCollecting_{false};
  void collectDiagnostics() {
    if (!bridge_ || diagnosticsCollecting_) return;
    const bool report=diagnosticSchedule_.Claim(int64_t(GetTickCount64()));
    if(!report&&!hostObservationLogsPending())return;
    if (diagnosticsCollector_.joinable()) diagnosticsCollector_.join();
    diagnosticsCollecting_ = true;
    try {
      diagnosticsCollector_ = std::thread([this,report] {
        flushHostObservationLogs();
        if(report)try { const auto value = bridge_->diagnostics(); if (value.size() <= 6144) text("{\"type\":\"host.diagnostics\",\"report\":" + value + '}'); } catch (...) { }
        diagnosticsCollecting_ = false;
      });
    } catch (...) { diagnosticsCollecting_ = false; }
  }
  void joinDiagnostics() { if (diagnosticsCollector_.joinable()) diagnosticsCollector_.join(); }
  // The only writer of this channel: every message leaves in fragments of at
  // most webSocketFragmentBytes (websocket_send.hpp: WinHTTP's PONG would
  // otherwise land inside a large frame and the relay drops the channel).
  DWORD writeMessage(bool text,const uint8_t* data,size_t size){return sendWebSocketMessageOn(socket_.load(),text,data,size);}
  // The newest capability report this channel wrote (resource_sampler.hpp). The
  // sending thread's alone, like publishOutgoing; each channel starts empty.
  HostHeartbeatCapabilities heartbeatCapabilities_;
  std::string readHeartbeatReport() { return bridge_->capabilitiesForSend(heartbeatCapabilities_.idleLeasePending); }
  std::string heartbeatCapabilities() { return bridge_ ? hostHeartbeatCapabilities(heartbeatCapabilities_, Clock::now(), [this] { return readHeartbeatReport(); }) : std::string(); }
  // A queued announcement or stream.info already carries a fresh report.
  // Publish it first so this deadline never triggers a second read or send.
  template<class Sink,class Now> bool publishSenderStep(const Outgoing* packet,Sink&& sink,Now&& now) {
    if(packet && !publishOutgoing(*packet,sink))return false;
    if(!heartbeatCapabilities_.idleLeasePending)return true;
    const auto changed=hostRefreshIdleReport(heartbeatCapabilities_,now(),[this]{return readHeartbeatReport();});
    if(!changed)return true;
    const auto message="{\"type\":\"host.capabilities\",\"capabilities\":"+*changed+'}';
    const std::vector<uint8_t> bytes(message.begin(),message.end());
    if(!sink(true,bytes))return false;
    bootReady(*changed);
    return true;
  }
  void sendLoop() {
    auto heartbeat = Clock::now();auto signinEligibilityAt=Clock::time_point{};
    ResourceSampler resources = ResourceSampler::System(); ResourceReportPolicy resourcePolicy; std::optional<ResourceReading> latestResources; auto resourceSampledAt = Clock::now() - std::chrono::seconds(2);
    heartbeatCapabilities_ = {};
    const auto finishSending=[this]{{std::lock_guard lock(queueMutex_);sending_=false;}queueCondition_.notify_all();};
    while (!stopped_) {
      input_.retry();
      Outgoing packet; bool found = false;
      // Idle: wake when the next sample or heartbeat is due (about every 2 s), sooner while an update's result is awaited.
      auto idle = hostSenderIdleWait(Clock::now(), resourceSampledAt, hostSenderWakeAnchor(heartbeat, heartbeatCapabilities_)); if (updater_) idle = updater_->wait(idle);
      { std::unique_lock lock(queueMutex_); queueCondition_.wait_for(lock, idle, [this] { return queueClosed_ || !queue_.empty(); }); if (queueClosed_) return; found = queue_.pop(packet); sending_ = found; }
      if(brokerStatus_&&brokerStatus_->expired(brokerAttempt_.load())){closeTransport("heartbeat_timeout");return;}
      collectDiagnostics();
      if(updater_)try{updater_->poll();}catch(...){ }
      // host-resources-v1: sampled about every 2 s (two cheap system calls);
      // goes out with each heartbeat, and sooner after a >= 5 point change.
      if (hostResourceSampleDue(Clock::now(), resourceSampledAt)) { resourceSampledAt = Clock::now(); try { latestResources = resources.Sample(); } catch (...) { latestResources.reset(); } }
      const bool resourcesEarly = latestResources && Clock::now() - heartbeat >= ResourceReportPolicy::kMinInterval && resourcePolicy.EarlyDue(*latestResources, Clock::now());
      const bool heartbeatDue = hostHeartbeatDue(Clock::now(), heartbeat);
      if(bridge_&&signinNegotiated_&&Clock::now()-signinEligibilityAt>=std::chrono::seconds(1)){signinEligibilityAt=Clock::now();const auto eligibility=bridge_->signinEligibility();if(!eligibility.empty()){if(const DWORD error=writeMessage(true,reinterpret_cast<const uint8_t*>(eligibility.data()),eligibility.size());error!=NO_ERROR){finishSending();closeTransport("send_failed",error);return;}}}
      if (!found && !resourcesEarly && !heartbeatDue && !heartbeatCapabilities_.idleLeasePending) continue;
      if (resourcesEarly || heartbeatDue) { const std::string capabilities = heartbeatCapabilities(); const std::string ping = "{\"type\":\"host.heartbeat\",\"version\":\"" MULTITAP_HOST_VERSION_UTF8 "\"" + (bridge_ ? ",\"capabilities\":" + capabilities : "") + (latestResources ? ",\"resources\":" + ResourcesJson(*latestResources, resourcesUptime_) : std::string()) + '}'; if (latestResources) resourcePolicy.Sent(*latestResources, Clock::now()); if (const DWORD error = writeMessage(true, reinterpret_cast<const uint8_t*>(ping.data()), ping.size()); error != NO_ERROR) { finishSending(); closeTransport("send_failed", error); return; } heartbeat = Clock::now(); if (bridge_) bootReady(capabilities); }
      DWORD sendError = NO_ERROR;
      if (!publishSenderStep(found ? &packet : nullptr,[&](bool text,const std::vector<uint8_t>& bytes){sendError=writeMessage(text,bytes.data(),bytes.size());return sendError==NO_ERROR;},[]{return Clock::now();})) { sendFailed(sendError); return; }
      if (found) finishSending();
      // Adaptive: a completed write (host uplink rate) and the remaining depth.
      if (found && !packet.text && adaptive_.active()) {
        adaptive_.written(packet.bytes.size());
        uint64_t oldestUs = 0; size_t depthBytes = 0, depthPackets = 0;
        { std::lock_guard lock(queueMutex_); if (!queue_.empty()) oldestUs = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - queue_.oldest()).count()); depthBytes = queue_.bytes(); depthPackets = queue_.packets(); }
        adaptive_.queue(oldestUs, depthBytes, depthPackets);
      }
    }
  }
  void run() {
    while (!stopped_) {
      std::thread sender;
      const auto attempt=brokerStatus_?brokerStatus_->begin():0;brokerAttempt_=attempt;const char* failure="network_unavailable";DWORD receiveError=0;uint32_t remoteCloseCode=0;bool machineRefused=false;
      try {
        const auto origin=verifiedCredentialOrigin(credentials_); report(L"클라우드 중계 서버에 연결 중…");
        Internet session(httpSession()), connection(WinHttpConnect(session.handle, origin.hostname.c_str(), origin.port, 0));
        Internet request(WinHttpOpenRequest(connection.handle, L"GET", L"/api/v1/hosts/channel", nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, origin.flags()));
        DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER; winCheck(WinHttpSetOption(request.handle, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects)), "Disable channel redirects");
        winCheck(WinHttpSetOption(request.handle, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0), "Request secure WebSocket");
        // Restart recovery (broker_reconnect.hpp): in a fast sequence a connection request without an answer gives way to the next dial.
        if(DWORD connectMs=reconnectWait_.connectMs();connectMs!=BrokerReconnectWait::normalConnectMs)WinHttpSetOption(request.handle,WINHTTP_OPTION_CONNECT_TIMEOUT,&connectMs,sizeof(connectMs));
        // host-route-v1: the request keeps the public name; only the address it resolves changes.
        routed_=false;std::wstring routeUsed;
        if(auto route=brokerRoute().current(GetTickCount64());!route.empty()){routed_=WinHttpSetOption(request.handle,WINHTTP_OPTION_RESOLUTION_HOSTNAME,const_cast<wchar_t*>(route.c_str()),DWORD(route.size()*sizeof(wchar_t)))!=FALSE;if(routed_)routeUsed=std::move(route);}
        // host-machine-v1 (credential_binding.hpp): the SMBIOS UUID of this Windows, when one could be read.
        const std::wstring authorization = L"Authorization: Host " + wide(credentials_.token) + L"\r\n" + (bridge_ ? L"X-Multitap-Host-Protocol: capabilities-v1\r\n" : L"") + (credentialMachineUuid(credentials_.machineUuid) ? L"X-Multitap-Host-Machine: " + wide(credentials_.machineUuid) + L"\r\n" : L"");
        const auto channelCheck=[&](BOOL ok,const char* operation){if(!ok){const auto error=GetLastError();if(error==ERROR_WINHTTP_SECURE_FAILURE||error==ERROR_WINHTTP_CLIENT_AUTH_CERT_NEEDED)failure="tls_failed";SetLastError(error);winCheck(FALSE,operation);}};
        channelCheck(WinHttpSendRequest(request.handle, authorization.c_str(), DWORD(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0), "Connect host channel"); channelCheck(WinHttpReceiveResponse(request.handle, nullptr), "Receive host channel handshake");
        DWORD code = 0, length = sizeof(code); winCheck(WinHttpQueryHeaders(request.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &length, WINHTTP_NO_HEADER_INDEX), "Read host channel status"); if (code != 101) {failure=code==401||code==403?"authorization_failed":"server_unavailable";if(code==403&&hostChannelRefusal(request.handle)=="host_machine_changed")machineRefused=true;throw std::runtime_error("Host channel HTTP " + std::to_string(code));}
        HINTERNET socket = WinHttpWebSocketCompleteUpgrade(request.handle, 0); if (!socket) winCheck(FALSE, "Upgrade host channel"); socket_ = socket;
        reconnectWait_.connected();
        if(brokerStatus_)brokerStatus_->upgraded(attempt);failure="transport_closed";
        if(bridge_)boot_->mark(BootStage::broker);
        // host-route-v2: while this channel lives, the session's side channels dial the address it went through.
        brokerRoute().channel(routeUsed);
        if(routed_)recordHostEvent("hostAction",{{"action",brokerRouteAction},{"stage",uint32_t(1)},{"ok",true}});
        { std::lock_guard lock(queueMutex_); queueClosed_ = false; sending_ = false; firstClose_ = nullptr; queue_.clear(); }
        diagnosticSchedule_.Reset();closingNegotiated_=false;resourcesUptime_=false;signinNegotiated_=false;channelState();
        if(bridge_)bridge_->mainConnected(socket,[this,socket](const std::string& value){try{return admitMainText(socket,value);}catch(...){return false;}},[this](HINTERNET expected){return expected&&socket_.load()==expected&&!stopped_;});
        {std::lock_guard lock(queueMutex_);queue_.clear();} // Old callbacks drained by lifecycle hooks; publish only this connection's fresh capabilities.
        sender = std::thread([this] { try{sendLoop();}catch(...){input_.reset();closeTransport("send_failed");} }); report(L"서버 응답 확인 중…");
        // Before capabilities: no session can bind to this channel yet, so a
        // released broker simply ignores this unknown message.
        if(updater_)try{text(updater_->hello());}catch(...){ }
        if(power_)try{text(power_->hello());}catch(...){ }
        announceCapabilities();
        std::array<uint8_t, 16384> buffer{}; std::string message;
        while (!stopped_ && socket_.load()) {
          DWORD received = 0; WINHTTP_WEB_SOCKET_BUFFER_TYPE type{};
          const DWORD result = WinHttpWebSocketReceive(socket, buffer.data(), DWORD(buffer.size()), &received, &type);
          if(result!=NO_ERROR){receiveError=result;break;}
          if(type==WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE){remoteCloseCode=hostChannelRemoteCloseCode([&](USHORT* status,void* reasonBuffer,DWORD capacity,DWORD* bytesUsed){return WinHttpWebSocketQueryCloseStatus(socket,status,reasonBuffer,capacity,bytesUsed);});break;}
          if (type != WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE && type != WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) {failure="protocol_rejected";throw std::runtime_error("Unexpected host control payload");}
          if (message.size() + received > 65536) {failure="protocol_rejected";throw std::runtime_error("Host control exceeds bounds");}message.append(reinterpret_cast<const char*>(buffer.data()), received);
          if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) { control(message,socket); message.clear(); }
        }
      } catch (const std::exception& error) { if (!stopped_) report(L"연결 대기: " + wide(error.what())); }
      // Anything else a control handler throws also ends only this channel and
      // reconnects; escaping run() would terminate the boot service.
      catch (...) { if (!stopped_) report(L"연결 대기"); }
      // host-route-v2: no live channel, no proof of the route for the side channels.
      brokerRoute().channel({});
      // A control message the Host refused: tell a broker that accepts it why.
      if (!stopped_ && std::string_view(failure) == "protocol_rejected") closingNotice("protocol_rejected");
      // A routed attempt that could not reach or trust the route: DNS for the next ones.
      if (routed_ && !stopped_ && (std::string_view(failure) == "network_unavailable" || std::string_view(failure) == "tls_failed")) {
        brokerRoute().failed(GetTickCount64());routed_=false;
        recordHostEvent("hostAction",{{"action",brokerRouteAction},{"stage",uint32_t(2)},{"ok",false}});
      }
      input_.reset(); closeTransport(failure, receiveError, remoteCloseCode); channelEnded(failure);
      if (sender.joinable()) sender.join(); joinDiagnostics();
      // host-machine-v1: the server says this registration belongs to another
      // machine (a copy of a registered desktop). Dialling again cannot succeed
      // and only fills its log: hand it to the service and stop.
      if (machineRefused && !stopped_) { if (machineChanged_) try { machineChanged_(); } catch (...) {} break; }
      // Released: 2 s after any end. After a broker restart or a lost channel
      // (broker_reconnect.hpp) 250 ms, 500 ms, then 1 s for a few dials; with a
      // stream kept for the next channel every 250 ms.
      const auto ended = GetTickCount64(), until = ended + channelEndWait(remoteCloseCode, channelLost(receiveError, remoteCloseCode));
      for (auto now = ended; !stopped_ && now < until; now = GetTickCount64()) { input_.retry(); std::this_thread::sleep_for(std::chrono::milliseconds(std::min<uint64_t>(100, until - now))); }
      if (resume_.expired(GetTickCount64())) stopStream();
    }
    report(L"연결 중지됨");
  }
  // thumbnail-capture-v1: the picture (binary, "TVP1") right before its result
  // on this ordered queue. A second request while one runs answers busy.
  void thumbnailRequest(const Json& message){
    const auto id=message.get("requestId").string();
    if(!bridge_||!validThumbnailRequestId(id))return;
    if(!thumbnails_.start([this,id]{
         ThumbnailShot shot;try{shot=bridge_->thumbnail();}catch(...){shot={};}
         if(shot.state==ThumbnailState::captured)enqueue({false,thumbnailPacket(id,shot.jpeg)});
         text(thumbnailResultJson(id,shot));}))
      text(thumbnailResultJson(id,ThumbnailShot{ThumbnailState::busy}));
  }
  // Declared last: destroyed (joined) first, while the queue it writes to and
  // the bridge (released after this Agent) still exist.
  ThumbnailRunner thumbnails_;
  // Likewise: its thread moves the mouse with input_ and answers through the queue.
  edge::Look edgeLook_{edgeEnv()};
};
}
