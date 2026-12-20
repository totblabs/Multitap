#pragma once
// Where a new stream's media start spends its time inside the session worker
// (connect_stages.hpp mediaMs, the start handed to the worker -> its first
// stream.info). Field 2026-12-06/07, a desktop with a vGPU: every phone start
// took 2.0-3.15 s there while the audio wait was 14-37 ms and a cold worker
// process needs about 0.2 s, so the time is spent between the worker's start
// and its GPU path, with no breakdown.
//
// The capture thread of a session's first single-output start measures its
// steps on one steady clock and sends them to the service just before its
// stream.info as a private worker packet (never forwarded). The service adds
// them to the first video's hostAction 200 stage 10 record. A resize restart
// reports its own stages in its stream.info instead (resize_stages.hpp).
// "First" is the worker's own count (mediaStartStagesDue), not the command's
// shape: a first start with a viewport carries a requestId and resizeId, as a
// resize does. Host 1.1.57 judged by that shape and so sent nothing for any
// current app (field 2026-12-07: two starts, no fields); MultitapHostMediaStartProbe
// runs the worker's real start with both shapes.
//   preMs      startStream -> the capture thread begins its capture (the
//              previous stream's stop, the command's checks, thread start)
//   deviceMs   the capture selection checked against the monitors again and
//              the warm D3D11 device handed over (media_warmup.hpp take(),
//              which may wait for a warm-up still creating it)
//   captureMs  the capture built on it (Windows Graphics Capture or GDI), and inside it
//              capGdiMs, capDeviceMs, capItemMs, capPoolMs, capSessionMs, capStartMs
//              (media.hpp CaptureBuildStages), and capListMs, which is inside capItemMs
//   capHold    when the capture's build began: 0 Windows' capture service was not held for this worker, 1 it was
//              still being asked for, 2 it was held (capture_service_hold.hpp)
//   wgcMs      a capture left on GDI made again (capture_wgc_retry.hpp)
//   encoderMs  the wait for the encoder once the capture is there: its whole open, or
//              what is left of an open that ran beside the capture's build
//   encoderOpenMs  the encoder's own open, wherever it ran
//   early      encoder_early.hpp earlyOpen*: 1 the encoder opened beside the capture's
//              build is the stream's, 0 none was started, 2 and 3 why it was opened again
//   setupMs    GPU path, priority and cursor set up
//   audioMs    the wait for the sound capture's start
//   workerMs   startStream -> stream.info as a whole
//   warm       take()'s answer: 1 the warm device was handed over, 0 none was
//              held, 2 to 4 why a held one was not used (mediaStartWarmMax)
// Fixed millisecond fields, diagnostics only: nothing decides on them.
#include "encoder_early.hpp"
#include "resize_stages.hpp"
#include "support.hpp"
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace host {
struct MediaStartStages {
  uint32_t preMs = 0, deviceMs = 0, captureMs = 0, wgcMs = 0, encoderMs = 0, setupMs = 0, audioMs = 0, workerMs = 0, warm = 0;
  uint32_t capGdiMs = 0, capDeviceMs = 0, capItemMs = 0, capPoolMs = 0, capSessionMs = 0, capStartMs = 0, encoderOpenMs = 0, early = 0, capListMs = 0, capHold = 0;
};
inline constexpr const char* mediaStartStagesType = "worker.media.stages";
// "warm" is the capture's take() answer (media_warmup.hpp captureTake*): 1 a warm device was handed on, 0 none was
// held, 2 it was removed, 3 it sat on another adapter than a new device would be created on, 4 the warm-up was late.
inline constexpr uint32_t mediaStartWarmMax = 4;
// "capHold" is CaptureServiceHold::standing().
inline constexpr uint32_t mediaStartHoldMax = 2;
// The fields of a packet and of the record.
inline constexpr size_t mediaStartStageCount = 19;

namespace detail {
template <class Stages, class Each> void eachMediaStartStage(Stages& stages, Each&& each) {
  each("preMs", "mediaPreMs", stages.preMs); each("deviceMs", "mediaDeviceMs", stages.deviceMs);
  each("captureMs", "mediaCaptureMs", stages.captureMs); each("wgcMs", "mediaWgcMs", stages.wgcMs);
  each("encoderMs", "mediaEncoderMs", stages.encoderMs); each("setupMs", "mediaSetupMs", stages.setupMs);
  each("audioMs", "mediaAudioMs", stages.audioMs); each("workerMs", "mediaWorkerMs", stages.workerMs);
  each("warm", "mediaWarm", stages.warm);
  each("capGdiMs", "mediaCapGdiMs", stages.capGdiMs); each("capDeviceMs", "mediaCapDeviceMs", stages.capDeviceMs);
  each("capItemMs", "mediaCapItemMs", stages.capItemMs); each("capPoolMs", "mediaCapPoolMs", stages.capPoolMs);
  each("capSessionMs", "mediaCapSessionMs", stages.capSessionMs); each("capStartMs", "mediaCapStartMs", stages.capStartMs);
  each("encoderOpenMs", "mediaEncoderOpenMs", stages.encoderOpenMs); each("early", "mediaEarly", stages.early);
  each("capListMs", "mediaCapListMs", stages.capListMs); each("capHold", "mediaCapHold", stages.capHold);
}
}  // namespace detail

// Whether a start of `session` reports its stages: the worker has sent none for this session yet.
inline bool mediaStartStagesDue(const std::string& sentFor, const std::string& session) { return !session.empty() && sentFor != session; }

inline std::string mediaStartStagesPacket(const std::string& session, MediaStartStages stages) {
  std::string out = std::string("{\"type\":\"") + mediaStartStagesType + "\",\"sessionId\":" + jsonQuote(session) + ",\"stages\":{";
  bool first = true;
  detail::eachMediaStartStage(stages, [&](const char* key, const char*, uint32_t& value) {
    if (!first) out += ','; first = false;
    out += '"'; out += key; out += "\":"; out += std::to_string(value);
  });
  return out + "}}";
}

// The service's reading of the packet: exactly its type, this session and the
// mediaStartStageCount fields, each a whole number of milliseconds within
// resizeStageMaxMs (warm within mediaStartWarmMax, early within earlyOpenMax, capHold within mediaStartHoldMax).
// Anything else is no record.
inline std::optional<MediaStartStages> mediaStartStagesFrom(const Json& value, const std::string& session) {
  const auto* fields = std::get_if<Json::Object>(&value.value);
  if (!fields || fields->size() != 3 || value.get("type").string() != mediaStartStagesType || session.empty() || value.get("sessionId").string() != session) return std::nullopt;
  const auto& members = value.get("stages");
  const auto* stageFields = std::get_if<Json::Object>(&members.value);
  if (!stageFields || stageFields->size() != mediaStartStageCount) return std::nullopt;
  MediaStartStages stages; bool valid = true;
  detail::eachMediaStartStage(stages, [&](const char* key, const char*, uint32_t& target) {
    const auto* number = std::get_if<double>(&members.get(key).value);
    const double maximum = std::string_view(key) == "warm" ? double(mediaStartWarmMax) : std::string_view(key) == "early" ? double(earlyOpenMax) : std::string_view(key) == "capHold" ? double(mediaStartHoldMax) : double(resizeStageMaxMs);
    if (!number || !std::isfinite(*number) || std::floor(*number) != *number || *number < 0 || *number > maximum) { valid = false; return; }
    target = uint32_t(*number);
  });
  if (!valid) return std::nullopt;
  return stages;
}

// For recordHostEvent, which leaves out a negative value: no packet, no fields.
inline int64_t mediaStageLogged(const std::optional<MediaStartStages>& stages, uint32_t MediaStartStages::*field) { return stages ? int64_t((*stages).*field) : -1; }

// The stage 10 record's field names with their values (the service writes the same names).
inline std::vector<std::pair<const char*, uint32_t>> mediaStartStageFields(MediaStartStages stages) {
  std::vector<std::pair<const char*, uint32_t>> out;
  detail::eachMediaStartStage(stages, [&](const char*, const char* name, uint32_t& value) { out.emplace_back(name, value); });
  return out;
}
}  // namespace host
