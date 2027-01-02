#pragma once
#include <cstdint>
#include "gpu_h264_nvenc_observation.hpp"

namespace host {
enum class EncoderGpuFailureSite : uint32_t {
  none = 0,
  candidateOpen = 1, candidateIdentity = 2, outputIdentity = 3,
  outputTiming = 4, outputAnnexB = 5, outputHeaders = 6,
  outputDelayed = 7, candidateReconfigure = 8, encoderInitialize = 9,
  encoderSubmit = 10, encoderReconfigure = 11,
  // gpu-capture-v1 texture input (gpu_capture.hpp): register, map, unmap.
  textureRegister = 12, textureMap = 13, textureUnmap = 14,
  nvencInputTimestamp = 100, nvencInputPitch = 101, nvencNeedMoreInput = 102,
  nvencOutputLock = 103, nvencOutputMetadata = 104, nvencOutputAnnexB = 105,
  nvencOutputUnlock = 106, nvencOutputWait = 107, nvencEndOfStream = 108,
  nvencInitialize = 109, nvencSubmit = 110, nvencReconfigure = 111,
  nvencOutputHardwareStatus = 112, nvencOutputBuffer = 113,
  nvencOutputTimestamp = 114, nvencOutputPictureType = 115,
  nvencOutputBaseline = 116, nvencOutputHeaders = 117,
  nvencOutputForcedIdr = 118, nvencOutputLongTerm = 119,
  // amf-open-v1 (gpu_h264_amf.cpp). nativeStatus: a plain number, an AMF_RESULT, or for a setting and an ability its
  // number * 100 + the AMF_RESULT (gpu_h264_amf_policy.hpp Ask; 0: taken, but another value is held).
  amfLibrary = 200,     // amfrt64.dll did not load: Windows' error
  amfVersion = 201,     // the installed runtime is older than the headers used: major << 24 | minor << 16 | sub
  amfContext = 202,     // step * 100 + AMF_RESULT: 1 version query, 2 AMFInit, 3 CreateContext, 4 InitDX11
  amfComponent = 203,   // the H.264 encoder could not be made: AMF_RESULT
  amfCapability = 204,  // what the card says of itself does not hold the picture: Ask 50-56
  amfSetting = 205,     // a setting the stream needs was refused: Ask
  amfInitialize = 206,  // Init: AMF_RESULT
  amfHeld = 207,        // after Init the encoder holds another value for a setting the stream needs: Ask
  amfInput = 208,       // a picture could not be brought to the card: AMF_RESULT
  amfSubmit = 209,      // SubmitInput: AMF_RESULT; the picture's own settings: Ask 47-49
  amfOutputWait = 210,  // nothing came before the deadline (0), or QueryOutput: AMF_RESULT
  amfOutput = 211,      // what came is not the stream asked for: OutputFault
  amfReconfigure = 212, // a live change was refused: Ask
  amfDevice = 213,      // the D3D11 device was lost: Windows' reason (HRESULT)
};
// amf-open-v1: what an encoder that opened went on without, told with its first picture (hostAction 254: missing, cause
// and win32). 0 throughout for every card that is not AMD's.
struct EncoderOpening {
  uint32_t refused = 0;  // bit n-1: the driver did not take setting n (gpu_h264_amf_policy.hpp Ask)
  uint32_t first = 0;    // the first of them * 100 + its AMF_RESULT; bit 30 set (Ask::usage): why ultra low latency was left
  uint32_t facts = 0;    // what the encoder is (openingFacts there)
  bool operator==(const EncoderOpening&) const = default;
};
inline constexpr bool validEncoderGpuFailureSite(uint32_t site) {
  // Fixed provider ranges; unused slots stay reserved for source-defined
  // substeps. Values outside these families never become private wire data.
  return site == 0 || (site >= 1 && site <= 15) ||
    (site >= 100 && site <= 119) || (site >= 200 && site <= 219) ||
    (site >= 300 && site <= 319);
}
struct EncoderGpuFailure {
  uint32_t site = 0, nativeStatus = 0, vendorId = 0, deviceId = 0;
  // Private observation only, never part of the released four-field failure
  // wire shape. The mutable candidate state outlives its existing close; only
  // the immutable scalar snapshot is retained after CPU fallback reset.
  gpu::NvencObservationSnapshot nvencObservation;
  std::shared_ptr<gpu::NvencObservationState> nvencPending;
  // The same answer would come again for as long as this process lives (gpu_h264_amf_policy.hpp CardMemory): no retry. Of
  // this process only, as the two above.
  bool lasting = false;
  // Said from what was learned earlier in this process: the card was not asked again. The one of these that is told, so that
  // its row (hostAction 255, `stale`) is not read as another attempt that failed.
  bool remembered = false;
  bool operator==(const EncoderGpuFailure&) const = default;
};
inline void bindEncoderGpuObservationPhase(EncoderGpuFailure& value, bool established) noexcept {
  if (value.nvencPending) value.nvencPending->phase(established);
}
inline void freezeEncoderGpuObservation(EncoderGpuFailure& value) noexcept {
  if (!value.nvencPending) return;
  value.nvencObservation = value.nvencPending->snapshot();
  value.nvencPending.reset();
}
// An AMD card is asked for no more pictures a second than its size allows (createAmfEncoder, gpu_h264_amf.cpp), and for 60 at
// most beside a card of another vendor. Above it the Host answers for the card, which says nothing of a card asked before it.
inline constexpr uint32_t amfRateNotAsked = 4300;  // Ask::frameRate, and no AMF_RESULT
inline constexpr bool encoderGpuRateNotAsked(const EncoderGpuFailure& value) {
  return value.site == uint32_t(EncoderGpuFailureSite::amfCapability) && value.nativeStatus == amfRateNotAsked;
}
inline constexpr bool encoderGpuFailureKnownVendor(uint32_t vendor) {
  return vendor == 0x10de || vendor == 0x1002 || vendor == 0x8086;
}
inline constexpr bool encoderGpuFailureDetailKnown(const EncoderGpuFailure& value) {
  if (!validEncoderGpuFailureSite(value.site) || !encoderGpuFailureKnownVendor(value.vendorId)) return false;
  if (value.site >= 100 && value.site <= 119) return value.vendorId == 0x10de;
  if (value.site >= 200 && value.site <= 219) return value.vendorId == 0x1002;
  if (value.site >= 300 && value.site <= 319) return value.vendorId == 0x8086;
  return true;  // Common sites (including unknown0) still need a known candidate vendor.
}
}
