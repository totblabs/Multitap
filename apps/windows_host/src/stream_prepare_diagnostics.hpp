#pragma once
#include <string_view>
#include "support.hpp"
#include "audio_capture_control.hpp"
#include "display_call_watch.hpp"
#include "encode_pace.hpp"
#include "layout_keep.hpp"
#include "speaker_mute.hpp"
namespace host {
struct StreamViewportDiagnostic {uint32_t nativeStage=0,nativeError=0,profileStage=0,nativeReason=0;bool consoleReturned=false;};
inline std::optional<StreamViewportDiagnostic> streamViewportDiagnostic(const Json& value){
  StreamViewportDiagnostic result;
  const auto integer=[&](const char* name,uint32_t maximum,uint32_t& target){const auto* number=std::get_if<double>(&value.get(name).value);if(!number||!std::isfinite(*number)||std::floor(*number)!=*number||*number<0||*number>maximum)return false;target=uint32_t(*number);return true;};
  const auto* fields=std::get_if<Json::Object>(&value.value);if(!fields)return {};
  if(fields->contains("nativeReason")&&!integer("nativeReason",255,result.nativeReason))return {};
  // 1..22 topology reasons, 23..38 fixed worker pre-change sites, 255 unknown.
  if(result.nativeReason>38&&result.nativeReason!=255)return {};
  if(fields->contains("consoleReturned")){const auto* bit=std::get_if<bool>(&value.get("consoleReturned").value);if(!bit)return {};result.consoleReturned=*bit;}
  if(!std::holds_alternative<bool>(value.get("ok").value)||!integer("nativeStage",9,result.nativeStage)||!integer("nativeError",UINT32_MAX,result.nativeError)||!integer("profileStage",7,result.profileStage)||(value.get("ok").boolean()&&(result.nativeStage||result.nativeError||result.profileStage||result.nativeReason)))return {};
  return result;
}
// Private pipe observations only. No arbitrary exception text, device identity,
// credentials, readiness or authorization is carried by this packet.
inline std::string streamPreparationPacket(const std::string& session,uint32_t stage,uint32_t error){
  if(session.empty()||session.size()>80||session.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")!=std::string::npos||!stage||stage>255)throw std::runtime_error("invalid_stream_diagnostic");
  return "{\"type\":\"worker.stream.failure\",\"sessionId\":"+jsonQuote(session)+",\"stage\":"+std::to_string(stage)+",\"error\":"+std::to_string(error)+'}';
}
inline constexpr uint32_t displayScaleSlowStage=55,slowCommandStage=56,trackSettledStage=59;
// 64: the worker of an administrator has no ordinary token to open copied files with (worker_service_binding.hpp workerSelectionToken,
// whose `failure` is the error). A failure: no file can be copied out of the desktop during this stream, which goes on.
inline constexpr uint32_t personTokenStage=64;
// The worker sends observations through the same packet as failures: stage 41 (the capture followed a new
// mode), 42 (the GPU priority that was applied) and 43 (the GPU path that was chosen, gpu_capture.hpp). Those
// are ok records; only a GPU path that broke (reasons 5-8) and every other stage are failures. Recorded
// ok:false, the observations would read as streaming failures in every Host log.
inline bool streamObservationOk(uint32_t stage,uint32_t error)noexcept{
  if(stage==41||stage==42)return true;
  if(stage==43){const uint32_t reason=error&0xffu;return reason<5||reason>8;}
  // 44: a UAC secure desktop of this unlocked session. 1 the notice was shown, 2 the desktop came back
  // (seconds<<8), 5 the SYSTEM helper streamed the real prompt (secure_desktop_scope.hpp), 6/7/8 the helper could
  // not launch / was lost / produced no frame and the notice stood in. All of these continue the stream. 3 and 4
  // are its ends (locked, 10-minute limit), which end the stream.
  if(stage==44){const uint32_t what=error&0xffu;return what==1||what==2||(what>=5&&what<=8);}
  // 45: the way back to the GPU encoder (encoder_gpu_retry.hpp): an attempt began (1) or the stream is on the GPU
  // encoder again (2); 3, 4 and 5 are a failed attempt and the end of the attempts.
  if(stage==45){const uint32_t kind=error&0xffu;return kind==1||kind==2;}
  // 46: where input went (secure_desktop_scope.hpp, system_input.hpp): counts and levels only, every one an
  // observation. The stream is never ended by any of them.
  if(stage==46)return true;
  // 53: lossless tiles began or ended a rest for a picture that keeps moving (tile_motion.hpp): an observation.
  // (51, the capture on GDI because WGC failed, is a failure and stays one.)
  if(stage==53)return true;
  // 54: the rate the stream's changed pictures really come at, which the encoder is told from then on
  // (arrival_frame_rate.hpp): an observation.
  if(stage==54)return true;
  // 55: a change of the Windows display scale took half a second or more (error = ms). It runs beside the worker's
  // command loop (worker_commands.hpp): an observation.
  if(stage==displayScaleSlowStage)return true;
  // 56: one command kept the worker's command loop for half a second or more (worker_commands.hpp slowCommandRecord):
  // the commands behind it waited. An observation; the stream goes on.
  if(stage==slowCommandStage)return true;
  if(stage==trackSettledStage)return true;
  // 60: Windows laid its displays out again under the stream, and the stream's layout was asked for (layout_keep.hpp). An
  // observation where it was put back or right already; a refused or failed one is a failure, whatever the stream does then.
  if(stage==layoutKeepRecordStage)return layoutKeepRecordOk(error);
  // 63: a monitor was switched on during the stream (layout_keep.hpp): an observation.
  if(stage==displayArrivedStage)return true;
  // 65: what an AMD card takes for a picture (encode_pace.hpp): an observation.
  if(stage==encodePaceRecordStage)return true;
  // 62: a call of Windows' display part that takes long (display_call_watch.hpp): a failure while it stands, an observation once it
  // came back.
  if(stage==displayCallStage)return displayCallCameBack(error);
  // 47: the stream's sound capture (audio_capture_control.hpp): started, restarting and a changed default
  // device are observations; a failed capture is a failure, which the capture itself answers by opening again.
  if(stage==audioCaptureRecordStage)return audioCaptureRecordOk(error);
  // 48: why a separated session's pointer was shown or hidden over a capture epoch (cursor_channel.hpp
  // CursorDiagnosis): counts only, all observations.
  if(stage==48)return true;
  // 49: a physical PC's speakers while it is streamed (speaker_mute.hpp): muted, restored, left alone and endpoints
  // that are not there are observations; a failed step and process loopback that did not open are failures, and
  // the stream goes on either way.
  if(stage==speakerMuteRecordStage)return speakerMuteRecordOk(error);
  return false;
}
// Stage 43 with reason 2 (gpu_capture.hpp gpuPathNoHardwareCapture): the capture ran on WARP or GDI, so the
// GPU path could not arm. The service answers it with one render adapter re-arm (native_display_service.hpp).
inline bool streamObservationNoHardwareCapture(uint32_t stage,uint32_t error)noexcept{return stage==43&&(error&0xffu)==2;}
inline std::optional<std::pair<uint32_t,uint32_t>> streamPreparationObservation(const Json& value,const std::string& session){
  const auto* fields=std::get_if<Json::Object>(&value.value);if(!fields||fields->size()!=4||value.get("type").string()!="worker.stream.failure"||session.empty()||value.get("sessionId").string()!=session)return {};
  const auto stage=value.get("stage").number(-1),error=value.get("error").number(-1);
  if(!std::isfinite(stage)||std::floor(stage)!=stage||stage<1||stage>255||!std::isfinite(error)||std::floor(error)!=error||error<0||error>UINT32_MAX)return {};
  return std::pair{uint32_t(stage),uint32_t(error)};
}
// 19: the session worker's stream start threw in its own checks, before its capture thread ran (agent.hpp, stream):
//     error = streamCaptureFailureCode of what it threw, 0 for a text that has no code. The client is told as for
//     a capture that failed: a resize restart's failure is the resize's, any other start's the stream's.
// 20: the session worker's command loop ended by an exception (service.hpp): error likewise. The worker restores
//     the display and stops; the service tells the Broker (worker_failed).
// Field 2026-11-26, a PC with its own monitor: 38 ms after a resize's own result said ok, the worker was stopping,
// with exit code 0 and no record. Nothing told the Broker, and the client waited out the 90 s of its resize.
inline constexpr uint32_t streamStartCheckStage=19,workerLoopExceptionStage=20;
// 57, 58: a stream of independent outputs ended by an exception of its capture thread (agent.hpp, localTrackStart): 57
//     before its outputs were announced (a start, or the restart after a resize), 58 while it ran. error likewise, or the HRESULT (wgcFailureCode). Until
//     Host 1.1.106 such an end left only the reason the client is told (GitHub 51950461709: capture_failed, four times).
// 59 (trackSettledStage): its outputs were not where the change before left them, and were waited for (track_source.hpp, settleTrackSources):
//     error = ms. An observation; stage 241 has the size of each output that moved.
inline constexpr uint32_t trackCaptureStartStage=57,trackCaptureRunStage=58;
inline uint32_t streamCaptureFailureCode(const std::string& text){
  // 14-20: the topology check of a running capture (capture_selection.hpp); before they all recorded 0.
  // 21-25: what a stream start checks before its capture thread (agent.hpp, startStream).
  // 26-31: a stream of independent outputs (track_source.hpp).
  static const std::array<const char*,31> known{"No initial virtual display frame","Virtual display geometry changed; reconnect","Virtual display geometry changed; reconnect the session","Interactive desktop is locked, secure or unavailable","Desktop capture is unavailable","Selected display rectangle cuts a monitor","Capture monitor pixel geometry mismatch","Selected displays are not contiguous","Desktop capture failed; check the interactive desktop","frame_layout_unsupported","frame_memory_unavailable","frame_memory_insufficient","encoder_format_unsupported",
    "Selected virtual monitor changed; reconnect the session","A console or unselected monitor intersects the capture area","Cannot validate the selected virtual monitor topology","Virtual monitors must be adjacent; gaps or console displays are not captured","Overlapping virtual monitors cannot be captured","Selected monitor lies outside the validated capture area","Invalid owned virtual monitor geometry",
    "Validated virtual display geometry required","Validated owned monitor selection is required","Invalid monitor coordinate","Only the selected owned virtual monitors can be captured","Invalid stream epoch",
    "capture_failed","invalid_track_request","encoder_failed","track_output_backpressure","Track capture stalled","capture_backend_changed"};
  for(size_t i=0;i<known.size();++i)if(text==known[i])return uint32_t(i+1); return 0;
}
// Only fixed public codes from the negotiated v2 vocabulary cross the wire.
// Legacy peers and arbitrary native exception messages retain their category.
inline const char* streamCapturePublicFailure(std::string_view text,const char* fallback,bool v2)noexcept{
  if(v2)for(const auto* code:{"frame_layout_unsupported","frame_memory_unavailable","frame_memory_insufficient","encoder_format_unsupported"})if(text==code)return code;
  return fallback;
}
inline bool streamInitialSdkUnsupported(bool v2,bool current,bool failed,uint32_t stage,uint32_t error)noexcept{
  return v2&&current&&failed&&stage==4&&error==ERROR_NOT_SUPPORTED;
}
inline uint32_t streamPreparationReasonCode(const std::string& reason){
  static const std::array<const char*,8> known{"worker_failed","capture_failed","virtual_display_required","no_interactive_session","host_maintenance","encoder_failed","initial_viewport_failed","native_stream_profile_pending"};
  for(size_t i=0;i<known.size();++i)if(reason==known[i])return uint32_t(i+1);return 0;
}
inline uint32_t streamProfileFailureCode(const std::string& reason){
  static const std::array<const char*,17> known{"native_stream_profile_identity_changed","native_stream_profile_recovery_required","native_stream_profile_console_unverified","native_stream_profile_launch_unverified","native_stream_profile_entry_failed","native_stream_profile_access_missing","native_stream_profile_topology_changed","native_stream_profile_path_unavailable","native_stream_profile_prepare_unacknowledged","native_stream_profile_validate_failed","native_stream_profile_apply_failed","native_stream_profile_verification_expired","native_stream_profile_foreign_changed","native_stream_profile_complete_unacknowledged","native_stream_profile_query_failed","native_stream_profile_failed","native_stream_profile_pending"};
  for(size_t i=0;i<known.size();++i)if(reason==known[i])return uint32_t(i+1);return 0;
}
}
