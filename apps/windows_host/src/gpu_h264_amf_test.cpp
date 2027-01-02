// amf-open-v1: gpu_h264_amf.cpp against a scripted AMF runtime (gpu_h264_amf_fake.hpp). Every setting is refused in turn
// with every kind of answer, and every wrong output is given in turn; the client's own decoder says what is left to see.
// No AMD card, driver, desktop or GPU is used: what a real driver answers only a connection to such a PC shows.
#include "gpu_h264.hpp"
#include "gpu_h264_amf_testing.hpp"
#include "gpu_h264_amf_fake.hpp"
#include "encoder_diagnostics.hpp"
#include "refresh_ceiling.hpp"
#include "support.hpp"
#include "remote_decoder.h"
#include <fstream>
#include <iostream>

namespace host {
struct EncoderGpuTestAccess {
  static void install(Encoder& encoder, std::unique_ptr<EncoderImplementation> implementation) {
    encoder.impl_ = std::move(implementation); encoder.backend_ = EncoderBackend::nvenc; encoder.gpuFallback_ = encoderGpuNone;
  }
  static void retry(Encoder& encoder, Encoder::GpuReopen reopen, std::function<uint64_t()> clock) { encoder.gpuReopen_ = std::move(reopen); encoder.gpuRetryClock_ = std::move(clock); }
  static const EncoderGpuFailure& failure(const Encoder& encoder) { return encoder.gpuFailure_; }
};
namespace gpu { std::unique_ptr<EncoderImplementation> createAmfEncoder(int width, int height, int fps, int bitrate, const Adapter& adapter, ID3D11Device* shared, bool alone = false); }
}
namespace {
using namespace host;
using fakeamf::Output;
using fakeamf::Script;
using fakeamf::script;
using fakeamf::seen;
using gpu::amf_detail::Ask;
using gpu::amf_detail::Need;
using gpu::amf_detail::askBit;
using gpu::amf_detail::askRecord;
using gpu::amf_detail::OutputFault;
using Site = EncoderGpuFailureSite;
int checks = 0, failures = 0; std::map<std::string, int> failedGroups; std::string group;
void expect(bool value, const std::string& what) {
  ++checks; if (value) return;
  ++failures; if (++failedGroups[group] <= 6) std::cerr << "FAIL [" << group << "] " << what << "\n";
}
std::string text(const std::wstring& name) { std::string out; for (const wchar_t c : name) out += char(c); return out; }
constexpr int W = 320, H = 180, Fps = 60, Bitrate = 4000000;
const gpu::Adapter card{7, 0x1002, 0x1900, "AMD fixture"};
struct Setting { Ask ask; const wchar_t* name; Need need; amf::AMFVariant wanted; };
const std::vector<Setting>& settings() {
  const auto n = [](amf_int64 value) { return amf::AMFVariant(value); }; const auto b = [](bool value) { return amf::AMFVariant(value); };
  static const std::vector<Setting> all{
    {Ask::profileLevel, AMF_VIDEO_ENCODER_PROFILE_LEVEL, Need::may, n(30)}, {Ask::referenceFrames, AMF_VIDEO_ENCODER_MAX_NUM_REFRAMES, Need::may, n(1)}, {Ask::longTermFrames, AMF_VIDEO_ENCODER_MAX_LTR_FRAMES, Need::may, n(0)},
    {Ask::temporalLayers, AMF_VIDEO_ENCODER_NUM_TEMPORAL_ENHANCMENT_LAYERS, Need::may, n(1)}, {Ask::consecutiveBPictures, AMF_VIDEO_ENCODER_MAX_CONSECUTIVE_BPICTURES, Need::may, n(0)},
    {Ask::qualityPreset, AMF_VIDEO_ENCODER_QUALITY_PRESET, Need::may, n(AMF_VIDEO_ENCODER_QUALITY_PRESET_SPEED)}, {Ask::lowLatency, AMF_VIDEO_ENCODER_LOWLATENCY_MODE, Need::may, b(true)}, {Ask::preEncode, AMF_VIDEO_ENCODER_PREENCODE_ENABLE, Need::may, n(0)},
    {Ask::smartAccess, AMF_VIDEO_ENCODER_ENABLE_SMART_ACCESS_VIDEO, Need::may, b(false)}, {Ask::fillerData, AMF_VIDEO_ENCODER_FILLER_DATA_ENABLE, Need::may, b(false)}, {Ask::adaptiveQuantization, AMF_VIDEO_ENCODER_ENABLE_VBAQ, Need::may, b(false)},
    {Ask::enforceHrd, AMF_VIDEO_ENCODER_ENFORCE_HRD, Need::may, b(true)}, {Ask::entropyCoding, AMF_VIDEO_ENCODER_CABAC_ENABLE, Need::may, n(AMF_VIDEO_ENCODER_CALV)}, {Ask::headerSpacing, AMF_VIDEO_ENCODER_HEADER_INSERTION_SPACING, Need::may, n(0)},
    {Ask::intraRefresh, AMF_VIDEO_ENCODER_INTRA_REFRESH_NUM_MBS_PER_SLOT, Need::may, n(0)}, {Ask::outputMode, AMF_VIDEO_ENCODER_OUTPUT_MODE, Need::may, n(0)}, {Ask::queryTimeout, AMF_VIDEO_ENCODER_QUERY_TIMEOUT, Need::may, n(0)},
    {Ask::inputProfile, AMF_VIDEO_ENCODER_INPUT_COLOR_PROFILE, Need::may, n(0)}, {Ask::outputProfile, AMF_VIDEO_ENCODER_OUTPUT_COLOR_PROFILE, Need::may, n(0)}, {Ask::inputPrimaries, AMF_VIDEO_ENCODER_INPUT_COLOR_PRIMARIES, Need::may, n(2)},
    {Ask::outputPrimaries, AMF_VIDEO_ENCODER_OUTPUT_COLOR_PRIMARIES, Need::may, n(2)}, {Ask::inputTransfer, AMF_VIDEO_ENCODER_INPUT_TRANSFER_CHARACTERISTIC, Need::may, n(2)}, {Ask::outputTransfer, AMF_VIDEO_ENCODER_OUTPUT_TRANSFER_CHARACTERISTIC, Need::may, n(2)},
    {Ask::fullRange, AMF_VIDEO_ENCODER_FULL_RANGE_COLOR, Need::may, b(false)}, {Ask::peakBitrate, AMF_VIDEO_ENCODER_PEAK_BITRATE, Need::may, n(Bitrate)}, {Ask::vbvBuffer, AMF_VIDEO_ENCODER_VBV_BUFFER_SIZE, Need::may, n(Bitrate / Fps)},
    {Ask::maximumPicture, AMF_VIDEO_ENCODER_MAX_AU_SIZE, Need::may, n(Bitrate / Fps * 4)},
    {Ask::bPictures, AMF_VIDEO_ENCODER_B_PIC_PATTERN, Need::never, n(0)}, {Ask::skipFrames, AMF_VIDEO_ENCODER_RATE_CONTROL_SKIP_FRAME_ENABLE, Need::never, b(false)}, {Ask::preAnalysis, AMF_VIDEO_ENCODER_PRE_ANALYSIS_ENABLE, Need::never, b(false)},
    {Ask::profile, AMF_VIDEO_ENCODER_PROFILE, Need::must, n(AMF_VIDEO_ENCODER_PROFILE_BASELINE)}, {Ask::frameSize, AMF_VIDEO_ENCODER_FRAMESIZE, Need::must, amf::AMFVariant(AMFConstructSize(W, H))}, {Ask::frameRate, AMF_VIDEO_ENCODER_FRAMERATE, Need::must, amf::AMFVariant(AMFConstructRate(Fps, 1))},
    {Ask::rateControl, AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD, Need::must, n(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_CBR)}, {Ask::targetBitrate, AMF_VIDEO_ENCODER_TARGET_BITRATE, Need::must, n(Bitrate)}, {Ask::idrPeriod, AMF_VIDEO_ENCODER_IDR_PERIOD, Need::must, n(0)},
  };
  return all;
}
std::vector<uint8_t> pixels(int frame, int width = W, int height = H) {
  std::vector<uint8_t> result(size_t(width) * height * 3 / 2, 128);
  for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) result[size_t(y) * width + x] = uint8_t(16 + (x + y + frame * 7) % 210);
  return result;
}
uint64_t time(int frame) { return uint64_t(frame) * 1000000 / Fps; }
struct Opened { std::unique_ptr<EncoderImplementation> encoder; uint32_t code = 0; EncoderGpuFailure failure; std::string error; };
// In the same process as the one before it: what was learned of the card stands (CardMemory).
Opened openAgain(int width = W, int height = H, int fps = Fps, int bitrate = Bitrate, ID3D11Device* device = nullptr, const gpu::Adapter& adapter = card) {
  Opened result; seen = {};
  try { result.encoder = gpu::createAmfEncoder(width, height, fps, bitrate, adapter, device); }
  catch (const gpu::Failure& error) { result.code = error.code(); result.failure = error.gpuFailure(); result.error = error.what(); }
  return result;
}
Opened open(int width = W, int height = H, int fps = Fps, int bitrate = Bitrate, ID3D11Device* device = nullptr) { gpu::amftesting::forget(); return openAgain(width, height, fps, bitrate, device); }
std::string told(const Opened& opened) { return opened.encoder ? "it opened" : "code " + std::to_string(opened.code) + " site " + std::to_string(opened.failure.site) + " native " + std::to_string(opened.failure.nativeStatus) + " (" + opened.error + ")"; }
// The stream as a client has it.
struct Viewer {
  multitap::RemoteDecoder decoder; std::vector<uint64_t> shown; bool broken = false;
  explicit Viewer(int width = W, int height = H) : width(width), height(height) { check(decoder.Initialize(width, height), "client decoder"); }
  void take(const Frame& frame) {
    if (FAILED(decoder.Decode(frame.bytes.data(), frame.bytes.size(), frame.ptsUs, [&](multitap::DecodedFrame&& picture) { if (picture.width != uint32_t(width) || picture.height != uint32_t(height)) broken = true; shown.push_back(picture.pts_us); }))) broken = true;
  }
  void end() { if (FAILED(decoder.Drain([&](multitap::DecodedFrame&& picture) { shown.push_back(picture.pts_us); }))) broken = true; }
  int width, height;
};
// A few pictures through an encoder that has opened. Empty: all came, decoded, at their times.
std::string runs(EncoderImplementation& encoder, int count = 3, int width = W, int height = H) {
  try {
    Viewer viewer(width, height); std::vector<uint64_t> given;
    for (int i = 0; i < count; ++i) {
      std::vector<Frame> out; const auto source = pixels(i, width, height); encoder.encode(source.data(), time(i), out);
      if (out.size() != 1 || out[0].ptsUs != time(i)) return "a picture is missing"; if (i == 0 && !out[0].key) return "the first is no IDR";
      viewer.take(out[0]); given.push_back(time(i));
    }
    viewer.end();
    if (viewer.broken || viewer.shown != given) return "the client does not decode it";
    return encoder.hardwareInfo().hardwareVerified ? "" : "not said to be verified";
  } catch (const gpu::Failure& error) { return std::string(error.what()) + " site " + std::to_string(error.gpuFailure().site) + " native " + std::to_string(error.gpuFailure().nativeStatus); }
  catch (const std::exception& error) { return error.what(); }
}
void works(const std::string& what, uint32_t refused, uint32_t first) {
  auto opened = open();
  if (!opened.encoder) { expect(false, what + ": given up, " + told(opened)); return; }
  const auto trouble = runs(*opened.encoder); const auto said = opened.encoder->hardwareInfo().opening;
  expect(trouble.empty(), what + ": " + trouble);
  expect(said.refused == refused && said.first == first, what + ": tells " + std::to_string(said.refused) + "/" + std::to_string(said.first) + " instead of " + std::to_string(refused) + "/" + std::to_string(first));
}
void givenUp(const std::string& what, uint32_t code, Site site, uint32_t native) {
  const auto opened = open();
  expect(!opened.encoder && opened.code == code && opened.failure.site == uint32_t(site) && opened.failure.nativeStatus == native, what + ": " + told(opened));
}
std::string record(uint32_t site, uint32_t native) { return std::to_string(site) + "/" + std::to_string(native); }

void plainCard() {
  group = "plain card"; script = {};
  auto opened = open(); if (!opened.encoder) { expect(false, told(opened)); return; }
  const auto trouble = runs(*opened.encoder, 30); expect(trouble.empty(), trouble);
  const auto info = opened.encoder->hardwareInfo(); using namespace gpu::amf_detail;
  expect(!info.opening.refused && !info.opening.first, "nothing was refused and something is said to be");
  expect((info.opening.facts & 255) == info.level && levelOf(info.level), "the level told is not that of the stream");
  expect((info.opening.facts >> 8 & 15) == 1, "one reference frame");
  expect((info.opening.facts & factRateStated) && (info.opening.facts & factLiveRate) && (info.opening.facts & factLiveBuffer) && !(info.opening.facts & (factOtherUsage | factOwnHeaders | factOwnColours | factTexture)), "the facts of a plain card: " + std::to_string(info.opening.facts));
  expect(info.statedMacroblockRate == 3000000 && info.vendorId == 0x1002 && info.deviceId == 0x1900, "what the card states");
  expect(seen.keys == 1 && seen.pictures == 30, "only the first picture is an IDR");
  const auto at = [&](const wchar_t* name) { return std::find(seen.asked.begin(), seen.asked.end(), name) - seen.asked.begin(); };
  expect(at(AMF_VIDEO_ENCODER_USAGE) == 0, "the usage is the first setting: it sets the defaults of the others");
  expect(at(AMF_VIDEO_ENCODER_B_PIC_PATTERN) < at(AMF_VIDEO_ENCODER_MAX_NUM_REFRAMES) && at(AMF_VIDEO_ENCODER_INTRA_REFRESH_NUM_MBS_PER_SLOT) < at(AMF_VIDEO_ENCODER_MAX_NUM_REFRAMES), "B pictures and intra refresh are there only with more than one reference");
  expect(at(AMF_VIDEO_ENCODER_PROFILE) < at(AMF_VIDEO_ENCODER_PROFILE_LEVEL), "the profile before its level");
  for (const auto& setting : settings()) expect(size_t(at(setting.name)) < seen.asked.size(), "not asked for: " + text(setting.name));
  opened.encoder.reset(); expect(seen.live == 0, "the encoder is let go");
  // The small encoder opened ahead (encoder-warm-v1, service.hpp).
  auto ahead = open(320, 192); expect(ahead.encoder && runs(*ahead.encoder, 2, 320, 192).empty(), "320x192: " + told(ahead));
}
void cardFigures() {
  group = "figures of the card";
  for (const auto* name : {AMF_VIDEO_ENCODER_CAP_MAX_BITRATE, AMF_VIDEO_ENCODER_CAP_MAX_PROFILE, AMF_VIDEO_ENCODER_CAP_MAX_LEVEL, AMF_VIDEO_ENCODER_CAP_MAX_THROUGHPUT}) {
    script = {}; script.figures.erase(name); works(text(name) + " is not given", 0, 0);
    script = {}; script.figures[name] = 0; works(text(name) + " is 0", 0, 0);
  }
  script = {}; script.figures.clear(); script.inputCaps = false; works("the card says nothing of itself", 0, 0);
  { auto opened = open(); if (opened.encoder && runs(*opened.encoder).empty()) expect(!(opened.encoder->hardwareInfo().opening.facts & gpu::amf_detail::factRateStated) && !opened.encoder->hardwareInfo().statedMacroblockRate, "a rate that is not stated is told as stated"); }
  script = {}; script.figures[AMF_VIDEO_ENCODER_CAP_MAX_THROUGHPUT] = 100; works("the stated rate is below the one asked for", 0, 0);
  script.initialize[1] = script.initialize[2] = AMF_FAIL; givenUp("the stated rate is below and Init fails: the next lower rate is tried", encoderGpuCapabilityUnsupported, Site::amfInitialize, AMF_FAIL);
  script = {}; script.acceleration = amf::AMF_ACCEL_SOFTWARE; givenUp("no hardware", encoderGpuCapabilityUnsupported, Site::amfCapability, askRecord(Ask::hardware, 0));
  script = {}; script.maximumWidth = 256; givenUp("the picture is wider than the card takes", encoderGpuCapabilityUnsupported, Site::amfCapability, askRecord(Ask::pictureSize, 0));
  script = {}; script.figures[AMF_VIDEO_ENCODER_CAP_MAX_LEVEL] = 10; givenUp("no level of the card holds the picture", encoderGpuCapabilityUnsupported, Site::amfCapability, askRecord(Ask::level, 0));
}
constexpr AMF_RESULT answers[] = {AMF_FAIL, AMF_ACCESS_DENIED, AMF_INVALID_ARG, AMF_OUT_OF_RANGE, AMF_NOT_IMPLEMENTED, AMF_NOT_SUPPORTED, AMF_NOT_FOUND};
void everyRefusal() {
  for (const auto& setting : settings()) for (const AMF_RESULT answer : answers) for (const bool readable : {true, false}) {
    group = setting.need == Need::may ? "a setting the stream can do without" : "a setting the stream needs";
    script = {}; script.refuse[setting.name] = answer; if (!readable) script.hidden.insert(setting.name);
    const auto what = text(setting.name) + " answered " + std::to_string(answer) + (readable ? ", held otherwise" : ", not readable");
    // A runtime that does not know B pictures, skipped pictures or a look ahead does none of them.
    const bool without = setting.need == Need::may || (setting.need == Need::never && !readable && (answer == AMF_NOT_IMPLEMENTED || answer == AMF_NOT_SUPPORTED || answer == AMF_NOT_FOUND));
    if (without) works(what, askBit(setting.ask), askRecord(setting.ask, answer));
    else givenUp(what, encoderGpuCapabilityUnsupported, Site::amfSetting, askRecord(setting.ask, answer));
  }
  group = "a setting that ends everything";
  for (const auto& setting : settings()) for (const auto& [answer, code] : {std::pair{AMF_OUT_OF_MEMORY, encoderGpuAllocationFailed}, {AMF_NO_DEVICE, encoderGpuDeviceLost}, {AMF_DIRECTX_FAILED, encoderGpuDeviceLost}}) {
    script = {}; script.refuse[setting.name] = answer; givenUp(text(setting.name) + " answered " + std::to_string(answer), code, Site::amfSetting, askRecord(setting.ask, answer));
  }
  group = "a refused setting that stands right already";
  for (const auto& setting : settings()) for (const AMF_RESULT answer : answers) {
    script = {}; script.refuse[setting.name] = answer; script.keeps[setting.name] = setting.wanted; works(text(setting.name) + " answered " + std::to_string(answer), 0, 0);
  }
  group = "a setting taken and not readable";
  for (const auto& setting : settings()) { script = {}; script.hidden.insert(setting.name); works(text(setting.name), 0, 0); }
  // Every setting at once that the stream can do without: a runtime that knows none of them.
  group = "nothing but the needed settings"; script = {}; uint32_t all = 0;
  for (const auto& setting : settings()) if (setting.need != Need::must) { script.refuse[setting.name] = AMF_NOT_FOUND; script.hidden.insert(setting.name); all |= askBit(setting.ask); }
  works("none of the others", all, askRecord(Ask::qualityPreset, AMF_NOT_FOUND));
}
void otherValues() {
  group = "a flag held as a number, a number held as a flag";
  for (const auto& setting : settings()) if (setting.wanted.type == amf::AMF_VARIANT_BOOL || (setting.wanted.type == amf::AMF_VARIANT_INT64 && (setting.wanted.int64Value == 0 || setting.wanted.int64Value == 1))) { script = {}; script.otherType.insert(setting.name); works(text(setting.name), 0, 0); }
  const auto other = [](const Setting& setting) -> amf::AMFVariant {
    if (setting.wanted.type == amf::AMF_VARIANT_BOOL) return amf::AMFVariant(!setting.wanted.boolValue); if (setting.wanted.type == amf::AMF_VARIANT_SIZE) return amf::AMFVariant(AMFConstructSize(640, 360));
    if (setting.wanted.type == amf::AMF_VARIANT_RATE) return amf::AMFVariant(AMFConstructRate(30, 1)); return amf::AMFVariant(setting.ask == Ask::profileLevel ? amf_int64(10) : setting.ask == Ask::profile ? amf_int64(100) : setting.wanted.int64Value * 2 + 3);
  };
  for (const auto& setting : settings()) {
    group = "taken, and another value is held"; script = {}; script.keeps[setting.name] = other(setting);
    if (setting.need == Need::may) works(text(setting.name), askBit(setting.ask), askRecord(setting.ask, 0)); else givenUp(text(setting.name), encoderGpuCapabilityUnsupported, Site::amfSetting, askRecord(setting.ask, 0));
    group = "another value from Init on"; script = {}; script.settles[setting.name] = other(setting);
    if (setting.need == Need::may) works(text(setting.name), askBit(setting.ask), askRecord(setting.ask, 0));
    else givenUp(text(setting.name), setting.ask == Ask::frameRate ? encoderGpuCapabilityUnsupported : encoderGpuInitializationFailed, Site::amfHeld, askRecord(setting.ask, 0));
  }
  group = "values that are right in other words"; script = {};
  script.settles[AMF_VIDEO_ENCODER_PROFILE] = amf::AMFVariant(amf_int64(AMF_VIDEO_ENCODER_PROFILE_CONSTRAINED_BASELINE)); script.settles[AMF_VIDEO_ENCODER_PROFILE_LEVEL] = amf::AMFVariant(amf_int64(42)); script.settles[AMF_VIDEO_ENCODER_FRAMERATE] = amf::AMFVariant(AMFConstructRate(60000, 1000));
  works("constrained baseline, a higher level, 60000/1000", 0, 0);
  script = {}; script.settles[AMF_VIDEO_ENCODER_FRAMESIZE] = amf::AMFVariant(AMFConstructSize(320, 192)); script.settles[AMF_VIDEO_ENCODER_TARGET_BITRATE] = amf::AMFVariant(amf_int64(3997696)); works("whole blocks, and a rate in steps", 0, 0);
  script = {}; script.refuseValue[{AMF_VIDEO_ENCODER_PROFILE, AMF_VIDEO_ENCODER_PROFILE_BASELINE}] = AMF_INVALID_ARG; works("only constrained baseline is known", 0, 0);
}
// amf-rate-v1: alone in its PC the card is asked for as many a second as the picture's size allows. One that does not open at
// a rate above 60 is asked for the next lower one, and nothing of that is learned against it.
Opened alone(int fps, int width = W, int height = H) {
  Opened result; seen = {};
  try { result.encoder = gpu::createAmfEncoder(width, height, fps, Bitrate, card, nullptr, true); }
  catch (const gpu::Failure& error) { result.code = error.code(); result.failure = error.gpuFailure(); result.error = error.what(); }
  return result;
}
void rates() {
  const auto before = std::exchange(group, "an AMD card alone"); gpu::amftesting::forget();
  for (const int fps : {60, 75, 90, 120}) {
    script = {}; auto fast = alone(fps); expect(fast.encoder != nullptr, std::to_string(fps) + " a second: " + told(fast)); if (!fast.encoder) continue;
    const auto trouble = runs(*fast.encoder); expect(trouble.empty(), std::to_string(fps) + " a second: " + trouble);
    expect(seen.pace.den && seen.pace.num == amf_uint32(fps) * seen.pace.den, std::to_string(fps) + " a second is not what the card was told: " + std::to_string(seen.pace.num) + "/" + std::to_string(seen.pace.den));
  }
  for (const int fps : {121, 144, 165, 240}) { const auto fast = alone(fps); expect(!fast.encoder && fast.code == encoderGpuCapabilityUnsupported && encoderGpuRateNotAsked(fast.failure) && !seen.opened, std::to_string(fps) + " a second was asked: " + told(fast)); }
  // The size says how many: nothing is opened for a rate that two real cards would not hold at it.
  for (const auto& [width, height, most] : {std::tuple{2560, 1440, 120}, {2960, 1848, 90}, {3840, 2160, 60}}) for (const int fps : {120, 90, 75, 61}) {
    if (fps <= most) continue; const auto large = alone(fps, width, height); expect(!large.encoder && encoderGpuRateNotAsked(large.failure) && !seen.opened, std::to_string(width) + "x" + std::to_string(height) + " at " + std::to_string(fps)); }
  // A driver that does not open above 60, and does not say why: 60 opens as if nothing else had been asked.
  for (const int takes : {60, 75, 90}) {
    script = {}; script.initializeAbove = takes; gpu::amftesting::forget(); int fps = 120; Opened last;
    for (const int step : {120, 90, 75, 60}) { fps = step; last = alone(step); if (last.encoder) break; expect(last.code == encoderGpuCapabilityUnsupported && !encoderGpuRateNotAsked(last.failure) && last.failure.site == uint32_t(Site::amfInitialize) && !last.failure.remembered, std::to_string(step) + " a second: " + told(last)); }
    expect(last.encoder && fps == takes && runs(*last.encoder).empty(), "a driver that takes " + std::to_string(takes) + " ended at " + std::to_string(fps) + ": " + told(last));
    last.encoder.reset(); expect(alone(60).encoder != nullptr && alone(120).code == encoderGpuCapabilityUnsupported, "a rate that was refused was held against the card");
  }
  // What is no answer about the rate stays what it is.
  script = {}; script.initialize[1] = AMF_NO_DEVICE; gpu::amftesting::forget(); { const auto gone = alone(120); expect(!gone.encoder && gone.code == encoderGpuDeviceLost, "a card that is gone: " + told(gone)); }
  // A card that never opens is learned at 60, and then no stream asks it again at any rate.
  script = {}; script.initialize[1] = script.initialize[2] = AMF_FAIL; gpu::amftesting::forget();
  for (const int fps : {120, 90, 75}) expect(alone(fps).code == encoderGpuCapabilityUnsupported, "a card that never opens, at " + std::to_string(fps));
  expect(alone(60).code == encoderGpuInitializationFailed && seen.opened == 3, "a card that never opens, at 60"); { const auto again = alone(120); expect(again.code == encoderGpuInitializationFailed && again.failure.remembered && !seen.opened, "the next stream asked it again: " + told(again)); }
  const gpu::Adapter nvidia{9, 0x10de, 0x2484, "NVIDIA fixture"}; const std::vector<gpu::Adapter> only{card}, mixed{nvidia, card}, other{nvidia};
  expect(gpu::amdAlone(only) && !gpu::amdAlone(mixed) && !gpu::amdAlone(other), "which PC has AMD cards only");
  script = {}; gpu::amftesting::forget(); group = before;
}
void steps() {
  group = "the steps before and after the settings"; using namespace gpu::amf_detail;
  script = {}; script.context = AMF_FAIL; givenUp("context", encoderGpuInitializationFailed, Site::amfContext, 301);
  script = {}; script.device = AMF_NOT_SUPPORTED; givenUp("the device", encoderGpuInitializationFailed, Site::amfContext, 410);
  script = {}; script.component = AMF_NOT_SUPPORTED; givenUp("the encoder", encoderGpuCapabilityUnsupported, Site::amfComponent, AMF_NOT_SUPPORTED);
  for (const AMF_RESULT answer : {AMF_FAIL, AMF_NOT_SUPPORTED, AMF_INVALID_ARG}) {
    script = {}; script.initialize[1] = answer; works("Init fails for ultra low latency", askBit(Ask::usage), askRecord(Ask::usage, answer));
    { auto opened = open(); expect(opened.encoder && runs(*opened.encoder).empty() && (opened.encoder->hardwareInfo().opening.facts & factOtherUsage) && seen.opened == 2 && seen.live == 1, "the other usage is told, and the first encoder is let go"); }
    script.initialize[2] = AMF_UNEXPECTED; givenUp("Init fails for both", encoderGpuInitializationFailed, Site::amfInitialize, answer);
    script = {}; script.refuseValue[{AMF_VIDEO_ENCODER_USAGE, 1}] = answer; works("ultra low latency is not known", askBit(Ask::usage), askRecord(Ask::usage, answer));
    script = {}; script.refuse[AMF_VIDEO_ENCODER_USAGE] = answer; givenUp("no usage is taken", encoderGpuCapabilityUnsupported, Site::amfSetting, askRecord(Ask::usage, answer));
  }
  // A setting the stream needs, refused only for ultra low latency: the other usage has it, and the record still names it.
  for (const auto& setting : settings()) if (setting.need != Need::may) {
    script = {}; script.usageOnly = 1; script.refuse[setting.name] = AMF_NOT_SUPPORTED; works(text(setting.name) + " is refused for ultra low latency", askBit(Ask::usage), askRecord(setting.ask, AMF_NOT_SUPPORTED));
  }
  // Init that fails over one setting, and does not say which: the encoder opens without those the stream does not need.
  for (const auto& setting : settings()) {
    script = {}; script.initializeWithout = setting.name; const auto what = "Init fails with " + text(setting.name);
    if (setting.need != Need::may) { givenUp(what, encoderGpuInitializationFailed, Site::amfInitialize, AMF_FAIL); continue; }
    works(what, askBit(Ask::usage), askRecord(Ask::usage, AMF_FAIL)); auto opened = open();
    expect(opened.encoder && seen.opened == 3 && seen.live == 1 && runs(*opened.encoder).empty() && opened.encoder->setBitrate(2000000) && (opened.encoder->hardwareInfo().opening.facts & (factNeededOnly | factOtherUsage)) == (factNeededOnly | factOtherUsage), what + ": what is told");
  }
  // Above 60 a second the card is not asked beside one of another vendor, whatever it takes: the next lower rate is tried,
  // and nothing is learned of it.
  script = {};
  for (const int fps : {61, 75, 120, 144, 240}) {
    const auto fast = open(W, H, fps); expect(!fast.encoder && fast.code == encoderGpuCapabilityUnsupported && encoderGpuRateNotAsked(fast.failure) && !fast.failure.lasting && !fast.failure.remembered && !seen.opened, std::to_string(fps) + " a second: " + told(fast));
    const auto next = openAgain(); expect(next.encoder && seen.opened == 1, "and 60 after it: " + told(next));
  }
  rates();
  script = {}; script.initializeAbove = 30; { const auto slow = open(); expect(!slow.encoder && slow.code == encoderGpuInitializationFailed, "60 a second is no rate that is too high: " + told(slow)); }
  script = {}; script.initialize[1] = AMF_NO_DEVICE; givenUp("the card is gone at Init", encoderGpuDeviceLost, Site::amfInitialize, AMF_NO_DEVICE); expect(seen.opened == 1, "a card that is gone is asked once");
}
std::optional<gpu::amf_detail::Sps> spsOf(const Frame& frame) { const auto place = gpu::amf_detail::findSps(frame.bytes); return place ? gpu::amf_detail::readSps(place->payload) : std::nullopt; }
// A stream as a person has it: the product's own choice of encoder and its way to the processor. `from`: the first picture
// that goes wrong. Nothing of the broken output may reach the viewer, and no picture may be missing.
void fallsBack(const std::string& what, int from, uint32_t code, uint32_t site, uint32_t native, const std::function<void(Encoder&, int)>& before = {}) {
  script.from = from; seen = {}; gpu::amftesting::forget();
  std::vector<gpu::Adapter> cards{card}; std::vector<std::string> used; Viewer viewer; std::vector<uint64_t> given; int keys = 0, count = from + 6, wrongKey = -1;
  Encoder encoder(W, H, Fps, Bitrate, {}, EncoderBackend::x264);
  encoder.setOutputObserver([&](const EncoderOutputObservation& value) { used.push_back(value.backend); });
  const auto begin = std::chrono::steady_clock::now(); int64_t longest = 0;
  try {
    EncoderGpuTestAccess::install(encoder, gpu::createVerifiedFromAdapters(cards, {gpu::Mode::automatic, {}}, {}, [](const gpu::Adapter& adapter) { return gpu::createAmfEncoder(W, H, Fps, Bitrate, adapter, nullptr); }));
    for (int i = 0; i < count; ++i) {
      if (before) before(encoder, i);
      const auto source = pixels(i); const auto asked = std::chrono::steady_clock::now();
      encoder.encode(source.data(), time(i), [&](Frame frame) { if (frame.key) { ++keys; if (i != 0 && i != from) wrongKey = i; } viewer.take(frame); given.push_back(frame.ptsUs); });
      longest = std::max<int64_t>(longest, std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - asked).count());
    }
    viewer.end();
  } catch (const std::exception& error) { expect(false, what + ": the stream ended, " + error.what()); return; }
  (void)begin;
  const auto& failure = EncoderGpuTestAccess::failure(encoder); const auto info = encoder.hardwareInfo();
  expect(encoder.backend() == EncoderBackend::x264 && info.gpuFallbackCode == code, what + ": goes on with " + encoder.backendName() + ", code " + std::to_string(info.gpuFallbackCode));
  expect(failure.site == site && failure.nativeStatus == native && failure.vendorId == 0x1002 && failure.deviceId == 0x1900, what + ": the record says " + record(failure.site, failure.nativeStatus) + " instead of " + record(site, native));
  expect(!viewer.broken && viewer.shown == given && int(given.size()) == count, what + ": the viewer sees " + std::to_string(viewer.shown.size()) + " of " + std::to_string(count) + " pictures");
  expect(wrongKey == -1 && keys == (from ? 2 : 1), what + ": IDRs " + std::to_string(keys));
  expect(used == (from ? std::vector<std::string>{"amf", "x264"} : std::vector<std::string>{"x264"}), what + ": a card that gave nothing usable is told as the encoder in use");
  expect(longest < 1500, what + ": a picture stood for " + std::to_string(longest) + " ms");
  expect(seen.live == 0, what + ": the card's encoder is let go");
}
void wrongOutput() {
  const struct { const char* what; Output output; uint32_t code; Site site; uint32_t native; bool later; } cases[] = {
    {"no output", Output::none, encoderGpuOutputTimeout, Site::amfOutputWait, 0, true},
    {"it wants more pictures first", Output::late, encoderGpuOutputContract, Site::amfOutput, uint32_t(OutputFault::delayed), true},
    {"bytes that are no H.264", Output::garbage, encoderGpuOutputContract, Site::amfOutput, uint32_t(OutputFault::stream), true},
    {"no bytes", Output::empty, encoderGpuOutputContract, Site::amfOutput, uint32_t(OutputFault::size), true},
    {"the first is no IDR", Output::predicted, encoderGpuOutputContract, Site::amfOutput, uint32_t(OutputFault::notIdr), false},
    {"a B picture", Output::bPicture, encoderGpuOutputContract, Site::amfOutput, uint32_t(OutputFault::pictureType), true},
    {"another size", Output::otherSize, encoderGpuOutputContract, Site::amfOutput, uint32_t(OutputFault::dimensions), true},
    {"another profile", Output::otherProfile, encoderGpuOutputContract, Site::amfOutput, uint32_t(OutputFault::profile), false},
    {"another picture's time", Output::wrongTime, encoderGpuOutputContract, Site::amfOutput, uint32_t(OutputFault::timestamp), true},
    {"two outputs for one picture", Output::twice, encoderGpuOutputContract, Site::amfOutput, uint32_t(OutputFault::additional), true},
    {"the card is lost", Output::lost, encoderGpuDeviceLost, Site::amfOutputWait, AMF_DIRECTX_FAILED, true},
  };
  for (const auto& one : cases) for (const int from : {0, 4}) {
    if (from && !one.later) continue;
    group = from ? "a card that goes wrong later" : "a card whose first picture is wrong";
    script = {}; script.output = one.output; fallsBack(std::string(one.what) + " at picture " + std::to_string(from), from, one.code, uint32_t(one.site), one.native);
  }
  group = "a card that refuses a picture";
  for (const int from : {0, 4}) {
    script = {}; script.submit = AMF_INVALID_ARG; fallsBack("SubmitInput", from, encoderGpuSubmissionFailed, uint32_t(Site::amfSubmit), AMF_INVALID_ARG);
    script = {}; script.submit = AMF_NO_DEVICE; fallsBack("SubmitInput, the card is gone", from, encoderGpuDeviceLost, uint32_t(Site::amfSubmit), AMF_NO_DEVICE);
    script = {}; script.query = AMF_FAIL; fallsBack("QueryOutput", from, encoderGpuOutputContract, uint32_t(Site::amfOutputWait), AMF_FAIL);
  }
  script = {}; script.allocate = AMF_OUT_OF_MEMORY; fallsBack("no memory for a picture", 0, encoderGpuAllocationFailed, uint32_t(Site::amfInput), AMF_OUT_OF_MEMORY);
  group = "a slow card"; script = {}; script.codingMs = 300; fallsBack("300 ms a picture", 1, encoderGpuOutputTimeout, uint32_t(Site::amfOutputWait), 0);
  group = "a card that never opens"; script = {}; script.refuse[AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD] = AMF_NOT_SUPPORTED;
  { const auto opened = open(); expect(!opened.encoder && opened.failure.nativeStatus == askRecord(Ask::rateControl, AMF_NOT_SUPPORTED), told(opened)); }
}
void headersAndColours() {
  using namespace gpu::amf_detail; group = "parameter sets and colours";
  const auto first = [&](const std::string& what, uint32_t fact) {
    auto opened = open(); if (!opened.encoder) { expect(false, what + ": " + told(opened)); return; }
    std::vector<Frame> out; const auto source = pixels(0);
    try { opened.encoder->encode(source.data(), 0, out); } catch (const std::exception& error) { expect(false, what + ": " + error.what()); return; }
    const auto unit = gpu::inspectAnnexB(out.at(0).bytes, encoderMaximumFrameBytes); const auto sps = spsOf(out[0]);
    expect(unit.valid && unit.idr && unit.sps && unit.pps && sps && coloursAsCoded(*sps), what + ": the IDR is not whole or its colours are wrong");
    expect((opened.encoder->hardwareInfo().opening.facts & fact) == fact, what + ": not told");
    auto again = open(); const auto trouble = again.encoder ? runs(*again.encoder, 4) : told(again); expect(trouble.empty(), what + ": " + trouble);
  };
  script = {}; script.output = Output::noHeaders; first("an IDR without its parameter sets", factOwnHeaders);
  script = {}; script.refusePicture[AMF_VIDEO_ENCODER_INSERT_SPS] = AMF_ACCESS_DENIED; script.refusePicture[AMF_VIDEO_ENCODER_INSERT_PPS] = AMF_ACCESS_DENIED; first("they cannot be asked for", factOwnHeaders);
  script = {}; script.output = Output::noHeaders; script.headersGiven = false; fallsBack("neither in the picture nor beside it", 0, encoderGpuOutputContract, uint32_t(Site::amfOutput), uint32_t(OutputFault::headers));
  script = {}; script.stream = {{"colormatrix", "bt709"}}; first("the stream says BT.709", factOwnColours | factColoursSaid);
  script = {}; script.stream = {{"fullrange", "on"}}; first("the stream says full range", factOwnColours);
  script = {}; script.typeUnsaid = true; first("the picture's type is not said", 0);
}
void whileRunning() {
  group = "while it runs"; script = {}; using namespace gpu::amf_detail;
  {
    auto opened = open(1280, 720, 60, 10000000); if (!opened.encoder) { expect(false, told(opened)); return; }
    auto& encoder = *opened.encoder; int frame = 0; Viewer viewer(1280, 720); int keys = 0;
    const auto next = [&] { std::vector<Frame> out; const auto source = pixels(frame, 1280, 720); encoder.encode(source.data(), time(frame), out); ++frame; if (out.at(0).key) ++keys; viewer.take(out[0]); return std::pair{seen.held[AMF_VIDEO_ENCODER_TARGET_BITRATE], seen.held[AMF_VIDEO_ENCODER_VBV_BUFFER_SIZE]}; };
    expect(next() == std::pair<amf_int64, amf_int64>{10000000, 166666}, "the opening rate");
    expect(encoder.setBitrate(4000000) && encoder.reportedBitrate() == 4000000 && next() == std::pair<amf_int64, amf_int64>{4000000, 66666}, "a lower rate with its buffer");
    expect(encoder.setBitrate(14000000) && encoder.reportedBitrate() == 14000000 && next().first == 14000000, "a higher rate");
    // Half the pictures: each gets the share of the target it has at that rate, and the target told to others stays.
    expect(encoder.setBitrate(6000000) && encoder.setFrameRate(30) && next().first == 12000000 && encoder.reportedBitrate() == 6000000, "a lower pace");
    expect(encoder.setBitrate(8000000) && next().first == 16000000 && encoder.reportedBitrate() == 8000000, "a rate at a lower pace");
    expect(encoder.setFrameRate(60) && next().first == 8000000 && encoder.reportedBitrate() == 8000000, "the full pace again");
    expect(keys == 1, "a change of rate costs no IDR");
    expect(encoder.setBitrate(100000000) && next().first <= 100000000 && encoder.reportedBitrate() >= 14000000, "above the level it runs at the level's bound");
    expect(!encoder.setBitrate(100), "below the smallest rate");
    // No picture, an IDR neither, is to be larger than four shares: the buffer, which stays one, does not hold it on this card.
    for (const int rate : {20000000, 3000000, 12000000}) expect(encoder.setBitrate(rate) && next().second == rate / 60 && seen.held[AMF_VIDEO_ENCODER_MAX_AU_SIZE] == rate / 60 * 4, "the largest picture at " + std::to_string(rate));
    expect(encoder.setBitrate(6000000) && encoder.setFrameRate(30) && next().second == 200000 && seen.held[AMF_VIDEO_ENCODER_MAX_AU_SIZE] == 800000 && encoder.setFrameRate(60), "the largest picture at a lower pace");
    // No long-term references and no other recovery: a lost picture is answered by an IDR (Encoder::recover).
    expect(!encoder.recover(time(1)) && !encoder.widenReferences(), "recovery that is not there is said to be there");
    encoder.requestKeyFrame(); next(); expect(keys == 2 && seen.keys == 2, "the IDR that was asked for"); next(); expect(keys == 2, "one IDR, once");
    viewer.end(); expect(!viewer.broken && int(viewer.shown.size()) == frame, "the client decodes all of it");
  }
  // An automatic rate opens at 20 Mbps. At half the pictures each has twice the bits, and the level has room for them.
  { script = {}; auto opened = open(1280, 720, 60, 20000000); std::vector<Frame> out; if (!opened.encoder) { expect(false, told(opened)); return; }
    auto& encoder = *opened.encoder; int frame = 0; const auto next = [&] { out.clear(); const auto source = pixels(frame, 1280, 720); encoder.encode(source.data(), time(frame++), out); return seen.held[AMF_VIDEO_ENCODER_TARGET_BITRATE]; };
    expect(next() == 20000000, "the opening rate of an automatic stream"); expect(encoder.setFrameRate(30) && next() == 40000000 && encoder.reportedBitrate() == 20000000, "1280x720 at half the pace: " + std::to_string(seen.held[AMF_VIDEO_ENCODER_TARGET_BITRATE]));
    expect(!encoder.setFrameRate(15) && next() == 50000000 && encoder.reportedBitrate() == 12500000, "a pace beyond the level is said to be held, or its rate told wrong: " + std::to_string(encoder.reportedBitrate())); expect(!encoder.setFrameRate(15), "the same pace once more");
    expect(encoder.setFrameRate(60) && next() == 20000000 && encoder.reportedBitrate() == 20000000, "and its own pace again"); }
  script = {}; script.refuseLive[AMF_VIDEO_ENCODER_PEAK_BITRATE] = AMF_ACCESS_DENIED; script.refuseLive[AMF_VIDEO_ENCODER_VBV_BUFFER_SIZE] = AMF_ACCESS_DENIED; script.refuseLive[AMF_VIDEO_ENCODER_MAX_AU_SIZE] = AMF_ACCESS_DENIED;
  { auto opened = open(); std::vector<Frame> out; const auto source = pixels(0); bool changed = false; try { opened.encoder->encode(source.data(), 0, out); changed = opened.encoder->setBitrate(2000000) && opened.encoder->reportedBitrate() == 2000000; } catch (...) { } expect(changed, "the peak and the buffer stay, the target goes"); }
  for (const AMF_RESULT answer : {AMF_ACCESS_DENIED, AMF_INVALID_ARG}) {
    script = {}; script.refuseLive[AMF_VIDEO_ENCODER_TARGET_BITRATE] = answer;
    fallsBack("the rate cannot be changed", 3, encoderGpuReconfigureFailed, uint32_t(Site::amfReconfigure), askRecord(Ask::targetBitrate, answer), [&](Encoder& encoder, int i) { if (i == 3) expect(encoder.setBitrate(2000000) && encoder.reportedBitrate() == 2000000, "the processor's encoder takes the rate"); });
    script = {}; script.refusePicture[AMF_VIDEO_ENCODER_FORCE_PICTURE_TYPE] = answer;
    fallsBack("an IDR cannot be asked for", 3, encoderGpuSubmissionFailed, uint32_t(Site::amfSubmit), askRecord(Ask::pictureType, answer), [&](Encoder& encoder, int i) { if (i == 3) { expect(!encoder.recover(time(1)), "no recovery"); encoder.requestKeyFrame(); } });
  }
  // Two outputs: one encoder each, on one card.
  group = "two encoders"; script = {}; seen = {}; gpu::amftesting::forget();
  { auto one = gpu::createAmfEncoder(W, H, Fps, Bitrate, card, nullptr), two = gpu::createAmfEncoder(640, 360, 30, Bitrate, card, nullptr); expect(seen.live == 2, "both are open");
    const auto first = runs(*one, 5), second = runs(*two, 5, 640, 360); expect(first.empty() && second.empty(), first + second); one.reset(); expect(seen.live == 1, "one is let go"); }
}
// An IDR answers every lost picture here, and a low target has room for one of a large picture only if the limit knows it.
void largestPicture() {
  group = "the largest picture"; script = {}; const auto blocks = [](int width, int height) { return amf_int64((width + 15) / 16) * ((height + 15) / 16); };
  const auto held = [](const wchar_t* name) { return seen.held[name]; };
  for (const auto& [width, height] : {std::pair{1920, 1080}, {3840, 2160}, {1280, 720}}) {
    const amf_int64 least = blocks(width, height) * gpu::amf_detail::leastBitsPerMacroblock; const auto what = std::to_string(width) + "x" + std::to_string(height);
    auto opened = open(width, height, 60, 2000000); if (!opened.encoder) { expect(false, what + ": " + told(opened)); continue; }
    int frame = 0; const auto source = pixels(0, width, height); const auto next = [&] { std::vector<Frame> out; opened.encoder->encode(source.data(), time(frame++), out); return out.size() == 1; };
    bool came = next(); expect(came && held(AMF_VIDEO_ENCODER_VBV_BUFFER_SIZE) == 33333 && held(AMF_VIDEO_ENCODER_MAX_AU_SIZE) == std::max<amf_int64>(133332, least), what + " at 2 Mbps: " + std::to_string(held(AMF_VIDEO_ENCODER_MAX_AU_SIZE)) + " bits");
    for (const int rate : {500000, 1000000, 8000000, 20000000}) { came = opened.encoder->setBitrate(rate) && next(); expect(came && held(AMF_VIDEO_ENCODER_VBV_BUFFER_SIZE) == rate / 60 && held(AMF_VIDEO_ENCODER_MAX_AU_SIZE) == std::max<amf_int64>(rate / 60 * 4, least), what + " at " + std::to_string(rate) + ": " + std::to_string(held(AMF_VIDEO_ENCODER_MAX_AU_SIZE)) + " bits"); }
  }
  // What an IDR takes at the highest QP, measured on x264 in the form this encoder is asked for (Baseline, CAVLC).
  // The number is the syntax's own (gpu_h264_amf_policy.hpp); a page of text from edge to edge only says what the limit means.
  constexpr int width = 1920, height = 1080; std::vector<uint8_t> grey(size_t(width) * height * 3 / 2, 128), page = grey;
  {
    BITMAPINFO info{}; info.bmiHeader = {sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB, 0, 0, 0, 0, 0}; void* bits = nullptr;
    const HDC canvas = CreateCompatibleDC(nullptr); const HBITMAP bitmap = CreateDIBSection(canvas, &info, DIB_RGB_COLORS, &bits, nullptr, 0); const HFONT font = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    const auto oldBitmap = SelectObject(canvas, bitmap), oldFont = SelectObject(canvas, font); PatBlt(canvas, 0, 0, width, height, WHITENESS);
    const std::wstring words = L"The quick brown fox jumps over the lazy dog while 1234567890 pictures a second leave the encoder; every line of this page is another part of it. "; std::wstring all; while (all.size() < 1000) all += words;
    for (int line = 0; line * 20 < height; ++line) TextOutW(canvas, 0, line * 20, all.c_str() + line * 37 % 140, 400);
    GdiFlush(); for (size_t i = 0; bits && i < size_t(width) * height; ++i) page[i] = uint8_t(16 + static_cast<const uint8_t*>(bits)[i * 4 + 1] * 219 / 255);
    SelectObject(canvas, oldBitmap); SelectObject(canvas, oldFont); DeleteObject(bitmap); DeleteObject(font); DeleteDC(canvas);
  }
  // The picture alone, without its parameter sets and x264's own note.
  const auto coded = [](const std::vector<uint8_t>& unit) { size_t all = 0; for (size_t i = 0, from = 0; i <= unit.size(); ++i) { const bool end = i == unit.size(), start = i + 3 < unit.size() && !unit[i] && !unit[i + 1] && unit[i + 2] == 1; if (!end && !start) continue; if (from && (unit[from] & 31) == 5) all += i - from; from = i + 3; } return all; };
  for (const auto& [what, source, least] : {std::tuple{"one colour", &grey, true}, {"a page of text", &page, false}}) {
    host::X264Settings settings; settings.threads = 1; settings.parameters = {{"qpmin", "51"}, {"qpmax", "51"}};
    std::vector<Frame> out; createX264Encoder(width, height, 60, 100000000, settings)->encode(source->data(), 0, out); const double bits = coded(out.at(0).bytes) * 8.0 / double(blocks(width, height));
    std::cout << "  an IDR of " << what << " at QP 51: " << bits << " bits for each macroblock\n"; if (least) expect(out[0].key && bits > 5 && bits <= gpu::amf_detail::leastBitsPerMacroblock, std::string("an IDR of ") + what + " at QP 51 is above the least that is asked for: " + std::to_string(bits));
  }
}
// A card of NVIDIA's as the Host sees it (x264 behind the interface): `takes` is the highest rate it opens at (gpu_h264_nvenc.cpp
// refuses a higher one with 37), and it may fail otherwise, when it opens or at its first picture.
struct Nvidia final : EncoderImplementation {
  static inline int takes = 240; static inline uint32_t failsOpening = 0, failsCoding = 0; static inline std::vector<int> asked;
  explicit Nvidia(int fps, int bitrate) { asked.push_back(fps); if (failsOpening || fps > takes) throw gpu::Failure(failsOpening ? failsOpening : uint32_t(encoderGpuCapabilityUnsupported), "NVIDIA fixture", gpu::failureDetail(Site::nvencInitialize, 8)); cpu = createX264Encoder(W, H, std::min(fps, 60), bitrate, {}); }
  void encode(const uint8_t* source, uint64_t pts, std::vector<Frame>& out) override { if (failsCoding) throw gpu::Failure(failsCoding, "NVIDIA fixture", gpu::failureDetail(Site::nvencOutputWait)); cpu->encode(source, pts, out); verified = true; }
  void finish(std::vector<Frame>& out) override { cpu->finish(out); }
  bool setBitrate(int value) override { return cpu->setBitrate(value); }
  int reportedBitrate() const override { return cpu->reportedBitrate(); }
  EncoderTuning reportedTuning() const override { return cpu->reportedTuning(); }
  void requestKeyFrame() override { cpu->requestKeyFrame(); }
  EncoderHardwareInfo hardwareInfo() const override { EncoderHardwareInfo info; info.initialized = true; info.hardwareVerified = verified; info.adapterLuid = 9; info.vendorId = 0x10de; info.deviceId = 0x2484; return info; }
  std::unique_ptr<EncoderImplementation> cpu; bool verified = false;
};
// A PC with a card of each: whatever is asked above 60 a second is answered as by the NVIDIA card alone, which is what Host
// 1.1.121 answered there, for on a real AMD card it never opened.
void besideNvidia() {
  group = "an AMD and an NVIDIA card"; const gpu::Adapter nvidia{9, 0x10de, 0x2484, "NVIDIA fixture"}; const auto source = pixels(0);
  const std::vector<gpu::Adapter> one{nvidia}, first{nvidia, card}, second{card, nvidia};
  // Who coded a picture at this rate; or the code and the card of what is told, as the callers of createEncoder have them.
  struct Said { uint32_t vendor = 0, code = 0, failed = 0, site = 0; bool operator==(const Said&) const = default; };
  const auto ask = [&](const std::vector<gpu::Adapter>& cards, int fps) -> Said {
    try {
      const auto encoder = gpu::createVerifiedFromAdapters(cards, {gpu::Mode::automatic, {}}, {}, [fps](const gpu::Adapter& adapter) -> std::unique_ptr<EncoderImplementation> { if (adapter.vendorId == 0x10de) return std::make_unique<Nvidia>(fps, Bitrate); return gpu::createAmfEncoder(W, H, fps, Bitrate, adapter, nullptr); });
      std::vector<Frame> out; encoder->encode(source.data(), 0, out); return {encoder->hardwareInfo().vendorId, 0, 0, 0};
    } catch (const gpu::Failure& error) { return {0, error.code(), error.gpuFailure().vendorId, error.gpuFailure().site}; }
  };
  // The service's question (stream_refresh.hpp supportedRate; -code: the measurement failed), and the stream's (Encoder, media.cpp).
  const auto highest = [&](const std::vector<gpu::Adapter>& cards) { uint32_t failed = 0; const int rate = RefreshCeiling::highest([&](int fps) { if (failed) return false; const auto said = ask(cards, fps); if (said.code && said.code != encoderGpuCapabilityUnsupported) failed = said.code; return !said.code; }); return failed ? -int(failed) : rate; };
  const auto stream = [&](const std::vector<gpu::Adapter>& cards, int fps) { for (;;) { const auto said = ask(cards, fps); if (fps <= 60 || said.code != encoderGpuCapabilityUnsupported) return std::pair{fps, said}; for (const int step : {165, 144, 120, 90, 75, 60}) if (step < fps) { fps = step; break; } } };
  script = {}; seen = {}; gpu::amftesting::forget(); Nvidia::failsOpening = Nvidia::failsCoding = 0;
  for (const auto* both : {&first, &second}) {
    const std::string order = both == &first ? " (NVIDIA first)" : " (AMD first)";
    for (const int takes : {240, 239, 165, 144, 120, 113, 75, 61, 60}) {
      Nvidia::takes = takes; const auto at = "an NVIDIA card that takes " + std::to_string(takes) + order; seen = {};
      Nvidia::asked.clear(); const int alone = highest(one); const auto before = std::exchange(Nvidia::asked, {}); const int now = highest(*both);
      expect(alone == takes && now == alone && Nvidia::asked == before && !seen.opened, at + ": " + std::to_string(now) + " is told, not " + std::to_string(alone));
      for (const int fps : {240, 165, 144, 120, 90, 75}) { const auto [rate, said] = stream(one, fps); const auto [mixed, by] = stream(*both, fps); if (rate > 60) expect(mixed == rate && by == said && by.vendor == 0x10de, at + ": a stream at " + std::to_string(fps) + " runs at " + std::to_string(mixed) + ", not " + std::to_string(rate)); else expect(mixed == 60 && by.vendor, at + ": a stream at " + std::to_string(fps)); }
    }
    // A failure that is no refusal is told as the NVIDIA card's own: the measurement is made again later, and the stream comes back.
    Nvidia::takes = 240;
    for (const bool opening : {true, false}) for (const uint32_t code : {encoderGpuInitializationFailed, encoderGpuOutputTimeout, encoderGpuDeviceLost}) {
      (opening ? Nvidia::failsOpening : Nvidia::failsCoding) = code; const int alone = highest(one), now = highest(*both); const auto said = ask(one, 144), by = ask(*both, 144); Nvidia::failsOpening = Nvidia::failsCoding = 0;
      expect(alone == -int(code) && now == alone && by == said && by.failed == 0x10de, "an NVIDIA card that fails with " + std::to_string(code) + order + ": " + std::to_string(now) + ", and code " + std::to_string(by.code) + " of site " + std::to_string(by.site));
    }
  }
  // At 60 the one helps the other out, and alone the AMD card is told as 60.
  Nvidia::takes = 30; expect(ask(first, 60).vendor == 0x1002 && highest(first) == 60 && highest({card}) == 60 && stream({card}, 240).first == 60 && stream({card}, 240).second.vendor == 0x1002, "60 a second"); Nvidia::takes = 240;
}
void textures() {
  group = "pictures from the capture's device"; Com<ID3D11Device> device; Com<ID3D11DeviceContext> context;
  if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context))) { expect(false, "no WARP device"); return; }
  const auto texture = [&](int frame) {
    const auto source = pixels(frame); D3D11_TEXTURE2D_DESC description{}; description.Width = W; description.Height = H; description.MipLevels = description.ArraySize = 1; description.Format = DXGI_FORMAT_NV12; description.SampleDesc.Count = 1; description.Usage = D3D11_USAGE_DEFAULT; description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA data{source.data(), W, 0}; Com<ID3D11Texture2D> made; check(device->CreateTexture2D(&description, &data, &made), "NV12 texture"); return made;
  };
  const auto stream = [&](const std::string& what, int expectedTextures, int expectedReads) {
    auto opened = open(W, H, Fps, Bitrate, device.Get()); if (!opened.encoder) { expect(false, what + ": " + told(opened)); return; }
    expect(opened.encoder->textureDevice() == device.Get(), what + ": not on the capture's device");
    Viewer viewer; int reads = 0;
    try {
      for (int i = 0; i < 5; ++i) { const auto picture = texture(i); const auto bytes = pixels(i); std::vector<Frame> out; opened.encoder->encodePicture({nullptr, picture.Get(), [&] { ++reads; return bytes.data(); }}, time(i), out); viewer.take(out.at(0)); }
      viewer.end();
    } catch (const std::exception& error) { expect(false, what + ": " + error.what()); return; }
    context->Flush(); expect(!seen.early, what + ": " + std::to_string(seen.early) + " textures went while the encoder had their picture"); expect(!fakeamf::Marker::live, what + ": " + std::to_string(fakeamf::Marker::live) + " textures were kept after their pictures");
    expect(!viewer.broken && viewer.shown.size() == 5, what + ": the client does not decode it"); expect(seen.textures == expectedTextures && reads == expectedReads, what + ": " + std::to_string(seen.textures) + " textures, " + std::to_string(reads) + " read back");
    const bool told = opened.encoder->hardwareInfo().opening.facts & gpu::amf_detail::factTexture; expect(told == (expectedTextures > 0), what + ": what is told of it"); expect((opened.encoder->textureDevice() != nullptr) == (expectedTextures > 0), what + ": which pictures it still takes");
  };
  script = {}; stream("textures", 5, 0);
  script = {}; script.wrap = AMF_NOT_SUPPORTED; stream("a texture cannot be wrapped", 0, 5);
  script = {}; script.submitTexture = AMF_INVALID_ARG; stream("a texture is not taken", 0, 5);
  script = {}; auto opened = open(W, H, Fps, Bitrate, device.Get()); script.device = AMF_DIRECTX_FAILED; auto refused = open(W, H, Fps, Bitrate, device.Get()); expect(opened.encoder && !refused.encoder, "a device that is refused twice");
  // A picture that fails: its texture stays until the encoder, which may still have it, is closed. And then it goes.
  group = "the texture of a picture that fails";
  for (const auto& [what, output, query] : {std::tuple{"no output", Output::none, AMF_OK}, {"it wants more pictures first", Output::late, AMF_OK}, {"bytes that are no H.264", Output::garbage, AMF_OK}, {"the card is lost", Output::lost, AMF_OK}, {"QueryOutput", Output::good, AMF_FAIL}}) for (const int from : {0, 2}) {
    script = {}; script.output = output; script.query = query; script.from = from; auto one = open(W, H, Fps, Bitrate, device.Get()); bool ended = false;
    try { for (int i = 0; i < 4; ++i) { const auto picture = texture(i); std::vector<Frame> out; one.encoder->encodePicture({nullptr, picture.Get(), {}}, time(i), out); } } catch (const gpu::Failure&) { ended = true; }
    expect(ended && seen.textures == from + 1, std::string(what) + ": it went on"); one.encoder.reset(); context->Flush();
    expect(!seen.early && !seen.live && !fakeamf::Marker::live, std::string(what) + " at " + std::to_string(from) + ": " + std::to_string(seen.early) + " went too early, " + std::to_string(fakeamf::Marker::live) + " stayed");
  }
}
// The runtime stays in the process when the encoder that loaded it is gone. (No AMD runtime here: a library of Windows
// that nothing in this test uses stands for it.)
void runtimeKept() {
  group = "the runtime stays loaded"; constexpr const wchar_t* name = L"avicap32.dll"; DWORD error = 1;
  expect(!GetModuleHandleW(name), "the library is there before anyone asked for it");
  const HMODULE first = gpu::keptLibrary(name, error); expect(first && !error && GetModuleHandleW(name) == first, "it did not load: " + std::to_string(error));
  for (int n = 0; first && n < 3; ++n) FreeLibrary(first);
  expect(first && GetModuleHandleW(name) == first, "it went when it was let go");
  expect(gpu::keptLibrary(name, error) == first && !error, "the next encoder got another one");
  expect(!gpu::keptLibrary(L"multitap-no-such.dll", error) && error == ERROR_MOD_NOT_FOUND, "a missing one is not told as missing: " + std::to_string(error));
  // No driver here to open one with: that an encoder gets AMD's library this way, and nothing lets it go, only the source says.
  std::ifstream file(MULTITAP_AMF_SOURCE, std::ios::binary); const std::string source((std::istreambuf_iterator<char>(file)), {}); const auto opens = source.find("void openRuntime("), ends = source.find("void openEncoder(");
  const auto count = [&](const std::string& what) { size_t n = 0; for (size_t at = 0; (at = source.find(what, at)) != std::string::npos; at += what.size()) ++n; return n; };
  expect(opens != std::string::npos && ends != std::string::npos && source.substr(opens, ends - opens).find("= keptLibrary(L\"amfrt64.dll\", error);") != std::string::npos, "an encoder gets the runtime another way");
  expect(count("LoadLibrary") == 1 && count("LoadPackagedLibrary") == 0 && count("FreeLibrary") == 0 && count("amfrt64.dll\"") == 1, "a library is loaded in another place, or let go");
}
// CardMemory: what a card has answered is not asked again by every stream, and every one of them is told the reason.
void learnt() {
  group = "a card that does not open"; const gpu::Adapter other{8, 0x1002, 0x1901, "another AMD fixture"};
  const auto never = [] { script = {}; script.initialize[1] = script.initialize[2] = AMF_FAIL; gpu::amftesting::forget(); };
  const auto reason = [](const Opened& opened) { return !opened.encoder && opened.code == encoderGpuInitializationFailed && opened.failure.site == uint32_t(Site::amfInitialize) && opened.failure.nativeStatus == AMF_FAIL; };
  const auto asks = [&](const std::string& what, int width, int height, int expected, ID3D11Device* device = nullptr, const gpu::Adapter& adapter = card) {
    const auto opened = openAgain(width, height, Fps, Bitrate, device, adapter); expect(seen.opened == expected && reason(opened), what + ": " + std::to_string(seen.opened) + " encoders were opened, " + told(opened)); expect(opened.failure.remembered == !expected && opened.failure.lasting == !expected, what + ": whether the card was asked");
  };
  never(); asks("the first stream", W, H, 3); asks("the second", W, H, 0); asks("the third", W, H, 0); asks("another size", 640, 360, 3); asks("a third size", 800, 600, 0); asks("the first size", W, H, 0); asks("another card", W, H, 3, nullptr, other);
  Com<ID3D11Device> device; check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr), "WARP device");
  never(); asks("the one opened ahead", 320, 192, 6, device.Get()); asks("the stream after it", 1280, 720, 6, device.Get()); asks("the next stream", 1280, 720, 0, device.Get()); asks("a resize", 1000, 700, 0, device.Get());
  // The Encoder asks for the next lower rate as long as the rate is what is refused (media.cpp).
  const auto ladder = [&](int from) { int all = 0; std::pair<int, int> end{0, 0}; for (const int fps : {240, 165, 144, 120, 90, 75, 60}) if (fps <= from) { const auto one = openAgain(W, H, fps); all += seen.opened; end = {fps, one.encoder ? 0 : int(one.code)}; if (one.code != encoderGpuCapabilityUnsupported) break; } return std::tuple{all, end.first, end.second}; };
  never(); { const auto [all, fps, code] = ladder(240); expect(all == 3 && fps == 60 && code == encoderGpuInitializationFailed, "240 a second and every rate below it: " + std::to_string(all) + " encoders were opened, code " + std::to_string(code)); } { const auto [all, fps, code] = ladder(240); expect(!all && code == encoderGpuInitializationFailed, "the next stream at 240: " + std::to_string(all)); }
  script = {}; gpu::amftesting::forget(); { const auto [all, fps, code] = ladder(240); expect(!code && fps == 60 && all == 1, "a card that works: " + std::to_string(fps)); }
  // Its driver was started anew: this card is asked again, and no other.
  never(); asks("before the reset", W, H, 3); asks("another size", 640, 360, 3); asks("another card", W, H, 3, nullptr, other); gpu::forgetAdapterFailures(card.luid); asks("after the reset", W, H, 3); asks("another size after it", 640, 360, 3); asks("and then no more", 800, 600, 0); asks("the other card", W, H, 0, nullptr, other);
  group = "what is asked again";
  for (const AMF_RESULT gone : {AMF_NO_DEVICE, AMF_DIRECTX_FAILED, AMF_OUT_OF_MEMORY}) { script = {}; script.initialize[1] = gone; gpu::amftesting::forget(); for (const int width : {320, 640, 800, 320}) { const auto opened = openAgain(width, H); expect(!opened.encoder && seen.opened == 1, "Init answered " + std::to_string(gone) + ": a card that is gone, or out of memory, is taken for one that does not open"); } script = {}; expect(openAgain().encoder != nullptr, "and it is back"); }
  script = {}; script.maximumWidth = 256; gpu::amftesting::forget(); for (const int width : {320, 640, 800}) expect(!openAgain(width, H).encoder && seen.opened == 1, "a picture too large is not asked for"); { const auto lesser = openAgain(256, 144); expect(lesser.encoder != nullptr, "pictures that are too large say nothing of a smaller one: " + told(lesser)); }
  script = {}; script.figures[AMF_VIDEO_ENCODER_CAP_MAX_THROUGHPUT] = 50000; script.initializeWider = 640; gpu::amftesting::forget();
  for (const int width : {1280, 1000, 800}) { expect(openAgain(width, 720).code == encoderGpuCapabilityUnsupported && seen.opened == 3, "above the stated rate"); expect(openAgain(width, 720).code == encoderGpuCapabilityUnsupported && !seen.opened, "above the stated rate, once more"); } { const auto lesser = openAgain(); expect(lesser.encoder != nullptr, "a rate above the card's figure says nothing of a smaller picture: " + told(lesser)); }
  // A card that has given a picture works: what fails then is the moment's.
  script = {}; { auto opened = open(); expect(opened.encoder && runs(*opened.encoder).empty(), "it works"); } script.initialize[1] = script.initialize[2] = AMF_FAIL;
  for (const int width : {320, 640, 800, 320}) { const auto opened = openAgain(width, H); expect(reason(opened) && seen.opened == 3, "a card that has worked is given up for good: " + std::to_string(seen.opened)); } script = {}; expect(openAgain().encoder != nullptr, "and it opens again");
}
// A card that opens and gives nothing stands the stream for the deadline: once, not at every retry, resize and stream.
void silent() {
  const std::vector<gpu::Adapter> cards{card}; const auto make = [&](ID3D11Device* device = nullptr) { return gpu::createVerifiedFromAdapters(cards, {gpu::Mode::automatic, {}}, {}, [device](const gpu::Adapter& adapter) { return gpu::createAmfEncoder(W, H, Fps, Bitrate, adapter, device); }); };
  struct Stream { Encoder encoder{W, H, Fps, Bitrate, {}, EncoderBackend::x264}; uint64_t now = 0; int reopened = 0, frame = 0, given = 0; std::vector<uint32_t> records; };
  const auto start = [&](Stream& stream) {
    EncoderGpuTestAccess::install(stream.encoder, make()); EncoderGpuTestAccess::retry(stream.encoder, [&](int, std::optional<uint64_t>, ID3D11Device*) { ++stream.reopened; return make(); }, [&] { return stream.now; });
    stream.encoder.setGpuRetryObserver([&](uint32_t kind, uint32_t, uint32_t) { stream.records.push_back(kind); });
  };
  const auto step = [](Stream& stream, int count) { for (int i = 0; i < count; ++i) { const auto source = pixels(stream.frame); stream.encoder.encode(source.data(), time(stream.frame++), [&](Frame) { ++stream.given; }); } };
  for (const auto& [output, code, site, native] : {std::tuple{Output::none, encoderGpuOutputTimeout, Site::amfOutputWait, 0u}, {Output::late, encoderGpuOutputContract, Site::amfOutput, uint32_t(OutputFault::delayed)}}) {
    group = "a card that never gave a picture"; const std::string what = output == Output::none ? "no output" : "it wants more pictures first";
    script = {}; script.output = output; gpu::amftesting::forget(); seen = {}; Stream one; start(one); step(one, 3);
    for (int i = 0; i < 30; ++i) { one.now += 10000000; step(one, 1); Sleep(1); }
    expect(one.given == 33 && one.encoder.backend() == EncoderBackend::x264 && one.encoder.hardwareInfo().gpuFallbackCode == uint32_t(code), what + ": the stream goes on with the processor");
    expect(!one.reopened && seen.submitted == 1 && one.records.empty(), what + ": it was tried again " + std::to_string(one.reopened) + " times, " + std::to_string(seen.submitted) + " pictures were given");
    // Each later stream is told the reason and writes it (hostAction 255), without an encoder being opened.
    for (int i = 0; i < 2; ++i) { const int opened = seen.opened; try { const auto next = make(); expect(false, what + ": the next stream asks it again"); } catch (const gpu::Failure& error) { expect(seen.opened == opened && error.code() == uint32_t(code) && error.gpuFailure().site == uint32_t(site) && error.gpuFailure().nativeStatus == native && error.gpuFailure().vendorId == 0x1002 && error.gpuFailure().lasting && error.gpuFailure().remembered, what + ": the next stream's record"); } }
    expect(!EncoderGpuTestAccess::failure(one.encoder).remembered, what + ": the attempt itself is told as a memory");
    // The driver was reset under the stream. Of another card that says nothing; this one is asked, and may give pictures now.
    script = {}; const int opened = seen.opened; one.encoder.renewDevice(card.luid + 1, nullptr); step(one, 2); expect(seen.opened == opened && one.encoder.backend() == EncoderBackend::x264, what + ": another card's driver");
    one.encoder.renewDevice(card.luid, nullptr); step(one, 3); expect(seen.opened == opened + 1 && one.encoder.backend() == EncoderBackend::amf && one.given == one.frame, what + ": after a driver reset the card is not asked");
  }
  // After its first picture, as before: a busy moment, and the way back thirty seconds later.
  group = "a card that missed one picture"; script = {}; script.output = Output::none; script.from = 4; gpu::amftesting::forget(); seen = {}; Stream two; start(two); step(two, 6); expect(two.encoder.backend() == EncoderBackend::x264, "the processor goes on");
  script.output = Output::good; two.now += 29000000; step(two, 2); expect(!two.reopened, "too early"); two.now += 2000000; for (int i = 0; i < 300 && two.encoder.backend() != EncoderBackend::amf; ++i) { step(two, 1); Sleep(5); }
  expect(two.reopened == 1 && two.encoder.backend() == EncoderBackend::amf && two.given == two.frame, "the card is asked again after a picture it missed");
  // The capture's textures are tried once. A card that gives nothing for them is asked with bytes, and may work.
  group = "a card that gives nothing for a texture"; Com<ID3D11Device> device; Com<ID3D11DeviceContext> context; check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context), "WARP device");
  D3D11_TEXTURE2D_DESC description{}; description.Width = W; description.Height = H; description.MipLevels = description.ArraySize = 1; description.Format = DXGI_FORMAT_NV12; description.SampleDesc.Count = 1; description.Usage = D3D11_USAGE_DEFAULT; description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  const auto source = pixels(0); const D3D11_SUBRESOURCE_DATA data{source.data(), W, 0}; Com<ID3D11Texture2D> texture; check(device->CreateTexture2D(&description, &data, &texture), "NV12 texture");
  const auto first = [&](Opened& opened) -> std::optional<EncoderGpuFailure> { std::vector<Frame> out; try { opened.encoder->encodePicture({nullptr, texture.Get(), [&] { return source.data(); }}, 0, out); return {}; } catch (const gpu::Failure& error) { return error.gpuFailure(); } };
  for (const bool bytes : {true, false}) {
    script = {}; script.texturesSilent = true; if (!bytes) script.output = Output::none; auto one = open(W, H, Fps, Bitrate, device.Get()); const auto lost = one.encoder && one.encoder->textureDevice() ? first(one) : std::nullopt; expect(lost && !lost->lasting, "the first, a texture"); one.encoder.reset();
    auto next = openAgain(W, H, Fps, Bitrate, device.Get()); if (!next.encoder) { expect(false, "it is not asked with bytes: " + told(next)); continue; } expect(!next.encoder->textureDevice(), "the textures are tried again"); const auto second = first(next); next.encoder.reset();
    if (!bytes) { expect(second && second->lasting, "the second, bytes"); const auto third = openAgain(W, H, Fps, Bitrate, device.Get()); expect(!third.encoder && !seen.opened && third.code == encoderGpuOutputTimeout, "a card that gives nothing either way is asked a third time"); continue; }
    expect(!second, "bytes are coded"); const auto after = openAgain(W, H, Fps, Bitrate, device.Get()); expect(after.encoder && !after.encoder->textureDevice(), "a card that works with bytes alone has the textures tried again");
  }
  // Another card may do what this one does not: the way back stays open for it, and only for it.
  group = "two cards"; const gpu::Adapter busy{9, 0x10de, 1, "a busy fixture"};
  for (const bool amdFirst : {true, false}) {
    script = {}; script.output = Output::none; gpu::amftesting::forget(); const std::vector<gpu::Adapter> both = amdFirst ? std::vector{card, busy} : std::vector{busy, card}; const auto source2 = pixels(0);
    const auto both2 = gpu::createVerifiedFromAdapters(both, {gpu::Mode::automatic, {}}, {}, [](const gpu::Adapter& adapter) -> std::unique_ptr<EncoderImplementation> { if (adapter.vendorId == 0x10de) throw gpu::Failure(encoderGpuOutputTimeout, "busy", gpu::failureDetail(Site::nvencOutputWait)); return gpu::createAmfEncoder(W, H, Fps, Bitrate, adapter, nullptr); });
    std::vector<Frame> out; try { both2->encode(source2.data(), 0, out); expect(false, "a picture came"); } catch (const gpu::Failure& error) { expect(!error.gpuFailure().lasting, "a card that was only busy is given up with the other"); }
  }
}
// How long the card takes, as the record tells it: of a card that has run a while, and of no other encoder.
void pace() {
  group = "the pace"; script = {}; script.codingMs = 2; seen = {}; std::vector<uint32_t> told; const std::vector<gpu::Adapter> cards{card};
  gpu::amftesting::forget(); Encoder encoder(W, H, Fps, Bitrate, {}, EncoderBackend::x264); encoder.setPaceObserver([&](uint32_t value) { told.push_back(value); });
  EncoderGpuTestAccess::install(encoder, gpu::createVerifiedFromAdapters(cards, {gpu::Mode::automatic, {}}, {}, [](const gpu::Adapter& adapter) { return gpu::createAmfEncoder(W, H, Fps, Bitrate, adapter, nullptr); }));
  const auto source = pixels(0); int frame = 0; const auto run = [&](int count) { for (int i = 0; i < count; ++i) encoder.encode(source.data(), time(frame++), [](Frame) {}); };
  run(120); expect(told.empty(), "told before there is enough of it"); run(1); expect(told.size() == 1, "not told after two seconds of pictures");
  if (!told.empty()) { const double mean = (told[0] & 0xffff) / 100.0, longest = (told[0] >> 16) / 10.0; expect(mean >= 2 && mean < 60 && longest + 0.1 >= mean, "a mean of " + std::to_string(mean) + " ms, longest " + std::to_string(longest)); std::cout << "  pace of a card that takes 2 ms: " << mean << " ms, longest " << longest << " ms\n"; }
  script.output = Output::garbage; script.from = seen.pictures; run(130); expect(encoder.backend() == EncoderBackend::x264 && told.size() == 1, "the processor's pace is told as the card's");
}
void diagnostics() {
  // What a worker tells of it (service.hpp writes the row): the same numbers, whole.
  group = "the record"; script = {}; script.refuse[AMF_VIDEO_ENCODER_ENABLE_VBAQ] = AMF_NOT_SUPPORTED; script.refuse[AMF_VIDEO_ENCODER_LOWLATENCY_MODE] = AMF_ACCESS_DENIED;
  auto opened = open(); if (!opened.encoder) { expect(false, told(opened)); return; }
  expect(opened.encoder->hardwareInfo().opening.facts == 0, "facts before the first picture"); expect(runs(*opened.encoder).empty(), "it runs");
  const auto said = opened.encoder->hardwareInfo().opening; expect(said.refused == (askBit(Ask::adaptiveQuantization) | askBit(Ask::lowLatency)) && said.first == askRecord(Ask::lowLatency, AMF_ACCESS_DENIED), "two refused settings and the first of them");
}
}
int main() {
  try {
    Runtime runtime; gpu::amftesting::factory = &fakeamf::factory;
    plainCard(); cardFigures(); everyRefusal(); otherValues(); steps(); headersAndColours(); whileRunning(); largestPicture(); besideNvidia(); textures(); runtimeKept(); learnt(); silent(); wrongOutput(); pace(); diagnostics();
    script = {}; seen = {};
    group = "what is left behind"; expect(fakeamf::Object<amf::AMFComponent>::objects == 0 && fakeamf::Object<amf::AMFContext>::objects == 0 && fakeamf::Object<amf::AMFSurface>::objects == 0 && fakeamf::Object<amf::AMFBuffer>::objects == 0 && fakeamf::Object<amf::AMFCaps>::objects == 0, "an object of the runtime was not released");
  } catch (const std::exception& error) { ++failures; std::cerr << "FAIL [" << group << "] ended: " << error.what() << "\n"; }
  for (const auto& [name, count] : failedGroups) std::cout << "  " << count << " of \"" << name << "\"\n";
  std::cout << "gpu_h264_amf_test: " << checks - failures << " of " << checks << " checks" << (failures ? ", FAILED\n" : " passed\n");
  return failures ? 1 : 0;
}
