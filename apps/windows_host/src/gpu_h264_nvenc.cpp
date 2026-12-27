// Multitap implementation using NVIDIA's MIT-licensed public API declarations.
// No SDK sample implementation, CUDA dependency or driver binary is bundled.
#include "gpu_h264.hpp"
#include "gpu_h264_nvenc_policy.hpp"
#include "gpu_h264_nvenc_config.hpp"
#include "gpu_h264_nvenc_testing.hpp"
#include "owned_output_size.hpp"
#include <nvEncodeAPI.h>
#include <optional>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <mutex>
#include <utility>

namespace host::gpu {
namespace nvenctesting { std::atomic<int> longTermSlots{0}; }
namespace {
void requireNv(NVENCSTATUS value, uint32_t code, const char* operation,
    EncoderGpuFailureSite site = EncoderGpuFailureSite::nvencInitialize) {
  if (value == NV_ENC_SUCCESS) return;
  if (value == NV_ENC_ERR_INVALID_VERSION) code = encoderGpuApiUnsupported;
  else if (value == NV_ENC_ERR_OUT_OF_MEMORY) code = encoderGpuAllocationFailed;
  else if (value == NV_ENC_ERR_DEVICE_NOT_EXIST || value == NV_ENC_ERR_INVALID_ENCODERDEVICE || value == NV_ENC_ERR_INVALID_DEVICE) code = encoderGpuDeviceLost;
  throw Failure(code, operation, failureDetail(site, uint32_t(value)));
}
template<class Function> Function exported(HMODULE module, const char* name) {
  const FARPROC address = GetProcAddress(module, name);
  if (!address) throw Failure(encoderGpuApiUnsupported, "NVENC API entry unavailable");
  static_assert(sizeof(Function) == sizeof(address));
  Function result; std::memcpy(&result, &address, sizeof(result)); return result;
}
struct Slot {
  NV_ENC_INPUT_PTR input = nullptr;
  NV_ENC_OUTPUT_PTR output = nullptr;
  HANDLE event = nullptr;
  bool registered = false;
};
struct Resources {
  HMODULE module = nullptr;
  void* encoder = nullptr;
  NV_ENCODE_API_FUNCTION_LIST api{};
  Com<ID3D11Device> device;
  Com<ID3D11DeviceContext> context;
  std::array<Slot, 4> slots;
  HANDLE flushEvent = nullptr;
  bool initialized = false, flushRegistered = false, pictureSubmitted = false, pictureMayBePending = false;
  // gpu-capture-v1: the capture's NV12 textures registered with this session
  // and the one mapped for the picture in flight (released after the drain).
  NvencRegistrationCache<Com<ID3D11Texture2D>, NV_ENC_REGISTERED_PTR, 4> registrations;
  NV_ENC_INPUT_PTR mapped = nullptr;
};
struct RetainedResources {
  Resources value;
  RetainedResources* next = nullptr;
};
struct ProcessQuarantine {
  std::mutex mutex;
  NvencProcessAdmission admission;
  RetainedResources* first = nullptr;
  uint32_t lastNativeStatus = 0;
};
static_assert(NV_ENC_PIC_TYPE_P == 0 && NV_ENC_PIC_TYPE_I == 2 && NV_ENC_PIC_TYPE_IDR == 3 && NV_ENC_PIC_TYPE_NONREF_P == 7);
ProcessQuarantine& processQuarantine() {
  // Intentionally no static destruction: an incomplete driver operation must
  // retain its DLL, D3D references, buffers and event handles until process exit.
  static auto* state = new ProcessQuarantine;
  return *state;
}
NvencCloseResult closeResources(Resources& state) noexcept {
  auto& api = state.api;
  const bool hadEncoder = state.encoder != nullptr;
  if (state.encoder) {
    const auto closed = nvencCloseInSdkOrder(state.pictureMayBePending, [&]() -> NvencDrainResult {
      if (!nvencNeedsEndOfStream(state.initialized, state.flushRegistered, state.pictureSubmitted)) return {};
      if (!ResetEvent(state.flushEvent)) return {true, false, false, GetLastError()};
      const NvencOutputDeadline deadline{GetTickCount64()};
      NV_ENC_PIC_PARAMS end{}; end.version = NV_ENC_PIC_PARAMS_VER;
      end.encodePicFlags = NV_ENC_PIC_FLAG_EOS; end.completionEvent = state.flushEvent;
      const NVENCSTATUS result = api.nvEncEncodePicture(state.encoder, &end);
      if (result != NV_ENC_SUCCESS) return {true, false, false, uint32_t(result)};
      const DWORD remaining = deadline.remaining(GetTickCount64());
      const DWORD wait = remaining ? WaitForSingleObject(state.flushEvent, remaining) : WAIT_TIMEOUT;
      return {true, true, wait == WAIT_OBJECT_0, wait};
    }, [&]() -> NvencNativeResult {
      // NVIDIA requires completed flush, then resource release, then destroy.
      // A failed step retains the rest; destroy is not a substitute for drain.
      if (state.mapped) {
        const auto result = api.nvEncUnmapInputResource(state.encoder, state.mapped);
        if (result != NV_ENC_SUCCESS) return {false, uint32_t(result)};
        state.mapped = nullptr;
      }
      for (auto& registration : state.registrations.entries) {
        if (!registration.live) continue;
        const auto result = api.nvEncUnregisterResource(state.encoder, registration.handle);
        if (result != NV_ENC_SUCCESS) return {false, uint32_t(result)};
        registration = {};
      }
      for (auto& slot : state.slots) {
        if (slot.registered) {
          NV_ENC_EVENT_PARAMS event{}; event.version = NV_ENC_EVENT_PARAMS_VER; event.completionEvent = slot.event;
          const auto result = api.nvEncUnregisterAsyncEvent(state.encoder, &event);
          if (result != NV_ENC_SUCCESS) return {false, uint32_t(result)};
          slot.registered = false;
        }
        if (slot.output) {
          const auto result = api.nvEncDestroyBitstreamBuffer(state.encoder, slot.output);
          if (result != NV_ENC_SUCCESS) return {false, uint32_t(result)};
          slot.output = nullptr;
        }
        if (slot.input) {
          const auto result = api.nvEncDestroyInputBuffer(state.encoder, slot.input);
          if (result != NV_ENC_SUCCESS) return {false, uint32_t(result)};
          slot.input = nullptr;
        }
      }
      if (state.flushRegistered) {
        NV_ENC_EVENT_PARAMS event{}; event.version = NV_ENC_EVENT_PARAMS_VER; event.completionEvent = state.flushEvent;
        const auto result = api.nvEncUnregisterAsyncEvent(state.encoder, &event);
        if (result != NV_ENC_SUCCESS) return {false, uint32_t(result)};
        state.flushRegistered = false;
      }
      return {true, 0};
    }, [&]() -> NvencNativeResult {
      const auto result = api.nvEncDestroyEncoder(state.encoder);
      return {result == NV_ENC_SUCCESS, uint32_t(result)};
    });
    if (!closed.released) return closed;
    state.encoder = nullptr;
  }
  for (auto& slot : state.slots) if (slot.event) { CloseHandle(slot.event); slot.event = nullptr; }
  if (state.flushEvent) { CloseHandle(state.flushEvent); state.flushEvent = nullptr; }
  if (state.module) { FreeLibrary(state.module); state.module = nullptr; }
  return {true, 0, hadEncoder ? NvencObservedClose::released : NvencObservedClose::noEncoder};
}
struct State : Resources {
  // Optional observation is allocated before driver resources. Its failure
  // is swallowed; it has no authority over encoding or cleanup.
  std::shared_ptr<NvencObservationState> observation = tryNvencObservation();
  // Allocate retention storage before creating any fallible driver resource.
  // Quarantine itself performs no allocation during exception unwinding.
  std::unique_ptr<RetainedResources> retention = std::make_unique<RetainedResources>();
  State() {
    auto& process = processQuarantine(); std::lock_guard lock(process.mutex);
    // A driver reset (or update) ends all work of a device, so a session kept because its close did not complete stands in
    // the way only while its own device is there. What it holds stays held.
    bool working = false;
    for (const auto* held = process.first; held; held = held->next) working |= held->value.device && SUCCEEDED(held->value.device->GetDeviceRemovedReason());
    if (!working) process.admission.reopen();
    if (!process.admission.acquire()) throw Failure(encoderGpuDeviceLost,
      "NVENC admission fenced after incomplete teardown", failureDetail(EncoderGpuFailureSite::nvencEndOfStream, process.lastNativeStatus));
  }
  ~State() {
    const auto closed = closeResources(*this);
    auto& process = processQuarantine(); std::lock_guard lock(process.mutex);
    if (closed.released) {
      (void)process.admission.release();
      if (observation) observation->closed(closed.disposition, closed.nativeStatus, process.admission.fenced);
      return;
    }
    (void)process.admission.retain(); process.lastNativeStatus = closed.nativeStatus;
    if (observation) observation->closed(closed.disposition, closed.nativeStatus, process.admission.fenced);
    retention->value = std::move(static_cast<Resources&>(*this));
    retention->next = process.first; process.first = retention.release();
  }
};
// The capture's device lies on exactly this adapter (LUID, vendor, device).
bool deviceOnAdapter(ID3D11Device* device, const Adapter& adapter) {
  Com<IDXGIDevice> dxgi; Com<IDXGIAdapter> actual; DXGI_ADAPTER_DESC description{};
  if (!device || FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) || FAILED(dxgi->GetAdapter(&actual)) || FAILED(actual->GetDesc(&description))) return false;
  const uint64_t luid = (uint64_t(uint32_t(description.AdapterLuid.HighPart)) << 32) | description.AdapterLuid.LowPart;
  return luid == adapter.luid && description.VendorId == adapter.vendorId && description.DeviceId == adapter.deviceId;
}
class NvencEncoder final : public EncoderImplementation {
 public:
  NvencEncoder(int width, int height, int fps, int bitrate, const Adapter& adapter, ID3D11Device* shared)
      : state_(std::make_unique<State>()), width_(width), height_(height), fps_(fps), bitrate_(bitrate), paced_(fps) {
    validateFrameMemory(width, height, 0, 12);
    if (adapter.vendorId != 0x10de) throw Failure(encoderGpuVendorUnsupported, "Selected adapter is not an NVIDIA GPU");
    Com<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) throw Failure(encoderGpuAdapterUnavailable, "NVENC adapter inventory unavailable");
    Com<IDXGIAdapter1> selected;
    for (UINT ordinal = 0; ordinal < 256; ++ordinal) {
      Com<IDXGIAdapter1> candidate;
      const HRESULT found = factory->EnumAdapters1(ordinal, &candidate);
      if (found == DXGI_ERROR_NOT_FOUND) break;
      if (FAILED(found)) throw Failure(encoderGpuAdapterUnavailable, "NVENC adapter inventory failed");
      DXGI_ADAPTER_DESC1 actual{};
      if (FAILED(candidate->GetDesc1(&actual))) continue;
      const uint64_t luid = (uint64_t(uint32_t(actual.AdapterLuid.HighPart)) << 32) | actual.AdapterLuid.LowPart;
      if (luid == adapter.luid && actual.VendorId == adapter.vendorId && actual.DeviceId == adapter.deviceId && !(actual.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) { selected = candidate; break; }
    }
    if (!selected) throw Failure(encoderGpuAdapterUnavailable, "Selected NVENC adapter disappeared");
    if (shared && deviceOnAdapter(shared, adapter)) {
      // gpu-capture-v1: the session opens on the capture's own device, so the
      // capture's NV12 textures go in without a copy. Capture and encode run on
      // one thread; WGC and the driver may use the device from others.
      state_->device = shared; shared->GetImmediateContext(&state_->context);
      Com<ID3D11Multithread> protection;
      if (SUCCEEDED(state_->device.As(&protection))) protection->SetMultithreadProtected(TRUE);
      sharedDevice_ = true;
    } else {
      // UNKNOWN plus the exact DXGI adapter never silently selects WARP or a
      // different GPU. Capture's existing WARP fallback remains independent.
      const HRESULT device = D3D11CreateDevice(selected.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        nullptr, 0, D3D11_SDK_VERSION, &state_->device, nullptr, &state_->context);
      if (FAILED(device)) throw Failure(encoderGpuInitializationFailed, "Selected NVENC D3D11 device could not be created");
    }
    state_->module = LoadLibraryExW(L"nvEncodeAPI64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!state_->module) throw Failure(encoderGpuDriverUnavailable, "Installed NVENC driver API unavailable");
    using Version = NVENCSTATUS(NVENCAPI*)(uint32_t*);
    using Create = NVENCSTATUS(NVENCAPI*)(NV_ENCODE_API_FUNCTION_LIST*);
    uint32_t maximum = 0;
    requireNv(exported<Version>(state_->module, "NvEncodeAPIGetMaxSupportedVersion")(&maximum), encoderGpuApiUnsupported, "Query NVENC driver API version");
    // The pinned 12.0 structure ABI supports RTX4090's original driver line;
    // newer 13.x drivers negotiate this existing API. Never relabel newer
    // structures as an older version or require 13.x for ordinary H264.
    if (maximum < ((NVENCAPI_MAJOR_VERSION << 4) | NVENCAPI_MINOR_VERSION)) throw Failure(encoderGpuApiUnsupported, "Installed NVENC API is older than this pinned structure ABI");
    auto& api = state_->api; api.version = NV_ENCODE_API_FUNCTION_LIST_VER;
    requireNv(exported<Create>(state_->module, "NvEncodeAPICreateInstance")(&api), encoderGpuApiUnsupported, "Create NVENC API function table");
    if (!api.nvEncOpenEncodeSessionEx || !api.nvEncDestroyEncoder || !api.nvEncGetEncodeCaps || !api.nvEncGetEncodeProfileGUIDCount || !api.nvEncGetEncodeProfileGUIDs ||
        !api.nvEncGetInputFormatCount || !api.nvEncGetInputFormats || !api.nvEncGetEncodePresetConfigEx || !api.nvEncInitializeEncoder ||
        !api.nvEncCreateInputBuffer || !api.nvEncDestroyInputBuffer || !api.nvEncCreateBitstreamBuffer || !api.nvEncDestroyBitstreamBuffer ||
        !api.nvEncLockInputBuffer || !api.nvEncUnlockInputBuffer || !api.nvEncEncodePicture || !api.nvEncLockBitstream || !api.nvEncUnlockBitstream ||
        !api.nvEncRegisterAsyncEvent || !api.nvEncUnregisterAsyncEvent || !api.nvEncReconfigureEncoder) throw Failure(encoderGpuApiUnsupported, "NVENC function table is incomplete");
    // Texture input is an addition: without these entries the byte path stays.
    textureInput_ = sharedDevice_ && api.nvEncRegisterResource && api.nvEncUnregisterResource && api.nvEncMapInputResource && api.nvEncUnmapInputResource;
    NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS open{}; open.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
    open.device = state_->device.Get(); open.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX; open.apiVersion = NVENCAPI_VERSION;
    requireNv(api.nvEncOpenEncodeSessionEx(&open, &state_->encoder), encoderGpuInitializationFailed, "Open selected GPU NVENC session");
    const auto cap = [&](NV_ENC_CAPS name, bool optional = false) -> uint32_t {
      NV_ENC_CAPS_PARAM query{}; query.version = NV_ENC_CAPS_PARAM_VER; query.capsToQuery = name; int value = 0;
      const auto result = api.nvEncGetEncodeCaps(state_->encoder, NV_ENC_CODEC_H264_GUID, &query, &value);
      if (optional && result != NV_ENC_SUCCESS) return 0;
      requireNv(result, encoderGpuCapabilityUnsupported, "Query selected GPU H264 capability");
      if (value < 0) throw Failure(encoderGpuCapabilityUnsupported, "GPU H264 capability is invalid");
      return uint32_t(value);
    };
    // encoder-rate-v1: NV_ENC_CAPS_MB_PER_SEC_MAX is a figure the driver states, 983,040 on the cards seen (the
    // macroblock rate of H.264 level 5.1). Taken as a limit it held a 1920x1080 stream at 120 pictures a second,
    // and a larger window at 60, on a card that codes such a picture in a few ms. It is no refusal here any more:
    // the card answers for itself when the encoder is initialized below. A configuration above the stated figure
    // whose parameters the card refuses is reported as an unsupported rate, so the caller tries the next lower rate
    // (media.cpp, stream_refresh.hpp) and the stream stays on the GPU; any other failure there is what it was
    // (tried again, or the CPU encoder). Whether a rate the card took is also held is the capture loop's to measure
    // (EncodeScaleController lowers the rate of a Host or a viewer that falls behind, as it did up to 120).
    const uint64_t statedRate = cap(NV_ENC_CAPS_MB_PER_SEC_MAX, true);
    const bool aboveStated = aboveStatedRate(statedRate, uint32_t(width), uint32_t(height), uint32_t(fps));
    Limits limits{cap(NV_ENC_CAPS_WIDTH_MIN, true), cap(NV_ENC_CAPS_HEIGHT_MIN, true), cap(NV_ENC_CAPS_WIDTH_MAX), cap(NV_ENC_CAPS_HEIGHT_MAX),
      cap(NV_ENC_CAPS_MB_NUM_MAX, true), 0};
    if (!pictureFits(limits, uint32_t(width), uint32_t(height), uint32_t(fps)) || !cap(NV_ENC_CAPS_ASYNC_ENCODE_SUPPORT) || !cap(NV_ENC_CAPS_SUPPORT_CUSTOM_VBV_BUF_SIZE))
      throw Failure(encoderGpuCapabilityUnsupported, "Selected GPU cannot satisfy the requested low-latency H264 picture");
    dynamicBitrate_ = cap(NV_ENC_CAPS_SUPPORT_DYN_BITRATE_CHANGE, true) != 0;
    caps_ = {int(std::min<uint32_t>(cap(NV_ENC_CAPS_NUM_MAX_LTR_FRAMES, true), 16))};
    uint32_t count = 0, actual = 0;
    requireNv(api.nvEncGetEncodeProfileGUIDCount(state_->encoder, NV_ENC_CODEC_H264_GUID, &count), encoderGpuCapabilityUnsupported, "Query GPU H264 profiles");
    if (!count || count > 256) throw Failure(encoderGpuCapabilityUnsupported, "GPU H264 profile inventory is invalid");
    std::vector<GUID> profiles(count);
    requireNv(api.nvEncGetEncodeProfileGUIDs(state_->encoder, NV_ENC_CODEC_H264_GUID, profiles.data(), count, &actual), encoderGpuCapabilityUnsupported, "Read GPU H264 profiles");
    if (actual > count || std::none_of(profiles.begin(), profiles.begin() + actual, [](const GUID& value) { return IsEqualGUID(value, NV_ENC_H264_PROFILE_BASELINE_GUID); }))
      throw Failure(encoderGpuCapabilityUnsupported, "GPU H264 Baseline profile unavailable");
    requireNv(api.nvEncGetInputFormatCount(state_->encoder, NV_ENC_CODEC_H264_GUID, &count), encoderGpuCapabilityUnsupported, "Query GPU H264 input formats");
    if (!count || count > 256) throw Failure(encoderGpuCapabilityUnsupported, "GPU H264 input inventory is invalid");
    std::vector<NV_ENC_BUFFER_FORMAT> formats(count); actual = 0;
    requireNv(api.nvEncGetInputFormats(state_->encoder, NV_ENC_CODEC_H264_GUID, formats.data(), count, &actual), encoderGpuCapabilityUnsupported, "Read GPU H264 input formats");
    if (actual > count || std::find(formats.begin(), formats.begin() + actual, NV_ENC_BUFFER_FORMAT_NV12) == formats.begin() + actual)
      throw Failure(encoderGpuCapabilityUnsupported, "GPU NV12 input unavailable");
    NV_ENC_PRESET_CONFIG preset{}; preset.version = NV_ENC_PRESET_CONFIG_VER; preset.presetCfg.version = NV_ENC_CONFIG_VER;
    requireNv(api.nvEncGetEncodePresetConfigEx(state_->encoder, NV_ENC_CODEC_H264_GUID, NV_ENC_PRESET_P1_GUID, NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY, &preset),
      encoderGpuCapabilityUnsupported, "Query GPU low-latency H264 preset");
    config_ = preset.presetCfg; nvencStreamingConfig(config_, fps, bitrate);
    init_.version = NV_ENC_INITIALIZE_PARAMS_VER; init_.encodeGUID = NV_ENC_CODEC_H264_GUID; init_.presetGUID = NV_ENC_PRESET_P1_GUID;
    init_.encodeWidth = uint32_t(width); init_.encodeHeight = uint32_t(height); init_.darWidth = uint32_t(width); init_.darHeight = uint32_t(height);
    init_.frameRateNum = uint32_t(fps); init_.frameRateDen = 1; init_.enableEncodeAsync = 1; init_.enablePTD = 1;
    init_.maxEncodeWidth = uint32_t(width); init_.maxEncodeHeight = uint32_t(height);
    init_.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY; init_.encodeConfig = &config_;
    const auto initialized = api.nvEncInitializeEncoder(state_->encoder, &init_);
    if (aboveStated && nvencRefusedConfiguration(initialized))
      throw Failure(encoderGpuCapabilityUnsupported, "Selected GPU did not take the requested H264 rate", failureDetail(EncoderGpuFailureSite::nvencInitialize, uint32_t(initialized)));
    requireNv(initialized, encoderGpuInitializationFailed, "Initialize selected GPU H264 encoder");
    state_->initialized = true; info_.statedMacroblockRate = statedRate;
    state_->flushEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!state_->flushEvent) throw Failure(encoderGpuAllocationFailed, "Allocate GPU flush event",
      failureDetail(EncoderGpuFailureSite::nvencEndOfStream, GetLastError()));
    NV_ENC_EVENT_PARAMS flush{}; flush.version = NV_ENC_EVENT_PARAMS_VER; flush.completionEvent = state_->flushEvent;
    requireNv(api.nvEncRegisterAsyncEvent(state_->encoder, &flush), encoderGpuInitializationFailed,
      "Register GPU flush event", EncoderGpuFailureSite::nvencEndOfStream); state_->flushRegistered = true;
    for (auto& slot : state_->slots) {
      NV_ENC_CREATE_INPUT_BUFFER input{}; input.version = NV_ENC_CREATE_INPUT_BUFFER_VER; input.width = uint32_t(width); input.height = uint32_t(height); input.bufferFmt = NV_ENC_BUFFER_FORMAT_NV12;
      requireNv(api.nvEncCreateInputBuffer(state_->encoder, &input), encoderGpuAllocationFailed, "Allocate GPU H264 input"); slot.input = input.inputBuffer;
      NV_ENC_CREATE_BITSTREAM_BUFFER output{}; output.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
      requireNv(api.nvEncCreateBitstreamBuffer(state_->encoder, &output), encoderGpuAllocationFailed, "Allocate GPU H264 output"); slot.output = output.bitstreamBuffer;
      slot.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
      if (!slot.event) throw Failure(encoderGpuAllocationFailed, "Allocate GPU completion event");
      NV_ENC_EVENT_PARAMS event{}; event.version = NV_ENC_EVENT_PARAMS_VER; event.completionEvent = slot.event;
      requireNv(api.nvEncRegisterAsyncEvent(state_->encoder, &event), encoderGpuInitializationFailed, "Register GPU completion event"); slot.registered = true;
    }
    info_.initialized = true; info_.adapterLuid = adapter.luid; info_.vendorId = adapter.vendorId; info_.deviceId = adapter.deviceId; info_.adapterName = adapter.description;
  }
  void encode(const uint8_t* nv12, uint64_t ptsUs, std::vector<Frame>& output) override {
    if (!nv12) throw Failure(encoderGpuOutputContract, "GPU input timestamp is invalid", failureDetail(EncoderGpuFailureSite::nvencInputTimestamp));
    requireTimestamp(ptsUs);
    auto& api = state_->api; auto& slot = state_->slots[size_t(frameCount_ % state_->slots.size())];
    NV_ENC_LOCK_INPUT_BUFFER input{}; input.version = NV_ENC_LOCK_INPUT_BUFFER_VER; input.inputBuffer = slot.input; input.doNotWait = 1;
    requireNv(api.nvEncLockInputBuffer(state_->encoder, &input), encoderGpuSubmissionFailed, "Lock GPU NV12 input", EncoderGpuFailureSite::nvencSubmit);
    if (!input.bufferDataPtr || input.pitch < uint32_t(width_)) { api.nvEncUnlockInputBuffer(state_->encoder, slot.input);
      throw Failure(encoderGpuOutputContract, "GPU NV12 pitch is invalid", failureDetail(EncoderGpuFailureSite::nvencInputPitch)); }
    auto* target = static_cast<uint8_t*>(input.bufferDataPtr);
    for (int row = 0; row < height_ + height_ / 2; ++row) std::memcpy(target + size_t(row) * input.pitch, nv12 + size_t(row) * size_t(width_), size_t(width_));
    requireNv(api.nvEncUnlockInputBuffer(state_->encoder, slot.input), encoderGpuSubmissionFailed, "Unlock GPU NV12 input", EncoderGpuFailureSite::nvencSubmit);
    submit(slot.input, NV_ENC_BUFFER_FORMAT_NV12, input.pitch, ptsUs, output, NvencObservedInput::bytes);
  }
  // gpu-capture-v1: the capture's NV12 texture of this session's own device is
  // registered (once, NvencRegistrationCache), mapped and encoded as it is.
  // Any other picture is encoded from its bytes.
  void encodePicture(const EncoderPicture& picture, uint64_t ptsUs, std::vector<Frame>& output) override {
    if (!picture.texture || !textureInput_ || !onDevice(picture.texture)) { EncoderImplementation::encodePicture(picture, ptsUs, output); return; }
    requireTimestamp(ptsUs);
    D3D11_TEXTURE2D_DESC desc{}; picture.texture->GetDesc(&desc);
    if (desc.Format != DXGI_FORMAT_NV12 || desc.Width != UINT(width_) || desc.Height != UINT(height_) || desc.ArraySize != 1 || desc.SampleDesc.Count != 1)
      throw Failure(encoderGpuOutputContract, "GPU NV12 picture does not match the encoder", failureDetail(EncoderGpuFailureSite::textureRegister));
    auto& api = state_->api;
    const auto handle = state_->registrations.acquire(Com<ID3D11Texture2D>(picture.texture), [&](const Com<ID3D11Texture2D>& texture) {
      NV_ENC_REGISTER_RESOURCE resource{}; resource.version = NV_ENC_REGISTER_RESOURCE_VER; resource.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX;
      resource.width = uint32_t(width_); resource.height = uint32_t(height_); resource.pitch = 0; resource.subResourceIndex = 0;
      resource.resourceToRegister = texture.Get(); resource.bufferFormat = NV_ENC_BUFFER_FORMAT_NV12; resource.bufferUsage = NV_ENC_INPUT_IMAGE;
      requireNv(api.nvEncRegisterResource(state_->encoder, &resource), encoderGpuAllocationFailed, "Register GPU NV12 picture", EncoderGpuFailureSite::textureRegister);
      if (!resource.registeredResource) throw Failure(encoderGpuOutputContract, "GPU NV12 picture registration is empty", failureDetail(EncoderGpuFailureSite::textureRegister));
      return resource.registeredResource;
    }, [&](NV_ENC_REGISTERED_PTR registered) {
      requireNv(api.nvEncUnregisterResource(state_->encoder, registered), encoderGpuSubmissionFailed, "Unregister GPU NV12 picture", EncoderGpuFailureSite::textureRegister);
    });
    NV_ENC_MAP_INPUT_RESOURCE map{}; map.version = NV_ENC_MAP_INPUT_RESOURCE_VER; map.registeredResource = handle;
    requireNv(api.nvEncMapInputResource(state_->encoder, &map), encoderGpuSubmissionFailed, "Map GPU NV12 picture", EncoderGpuFailureSite::textureMap);
    if (!map.mappedResource) throw Failure(encoderGpuOutputContract, "GPU NV12 picture mapping is empty", failureDetail(EncoderGpuFailureSite::textureMap));
    // A failed picture stays mapped: the close path unmaps it after its drain.
    state_->mapped = map.mappedResource;
    submit(map.mappedResource, map.mappedBufferFmt, uint32_t(width_), ptsUs, output, NvencObservedInput::texture);
    requireNv(api.nvEncUnmapInputResource(state_->encoder, map.mappedResource), encoderGpuSubmissionFailed, "Unmap GPU NV12 picture", EncoderGpuFailureSite::textureUnmap);
    state_->mapped = nullptr;
  }
  ID3D11Device* textureDevice() const override { return textureInput_ ? state_->device.Get() : nullptr; }
 private:
  bool onDevice(ID3D11Texture2D* texture) const { Com<ID3D11Device> owner; texture->GetDevice(&owner); return owner.Get() == state_->device.Get(); }
  void requireTimestamp(uint64_t ptsUs) const {
    if (ptsUs > uint64_t(INT64_MAX) || (havePts_ && ptsUs <= lastPts_) || frameCount_ == UINT64_MAX)
      throw Failure(encoderGpuOutputContract, "GPU input timestamp is invalid", failureDetail(EncoderGpuFailureSite::nvencInputTimestamp));
  }
  // One picture (an input buffer, or a mapped texture) to one validated output.
  EncoderGpuFailure observedFailure(EncoderGpuFailureSite site, uint32_t nativeStatus) const {
    auto detail = failureDetail(site, nativeStatus);
    detail.nvencPending = state_->observation;
    return detail;
  }
  void submit(NV_ENC_INPUT_PTR inputBuffer, NV_ENC_BUFFER_FORMAT format, uint32_t pitch, uint64_t ptsUs, std::vector<Frame>& output, NvencObservedInput input) {
    if (code(inputBuffer, format, pitch, ptsUs, output, input)) return;
    // The answer to a LOSS was coded from something else than the slot asked for (the encoder's
    // own report), so the client could not rebuild it. It is not published: the same picture
    // is coded again as an IDR, and this encoder marks and uses no slot any more.
    longTerm_.reset(); longTermEnded_ = true; keyRequested_ = true;
    if (!code(inputBuffer, format, pitch, ptsUs, output, input)) throw Failure(encoderGpuOutputContract, "GPU H264 recovery IDR is missing", failureDetail(EncoderGpuFailureSite::nvencOutputLongTerm));
  }
  // False, with nothing published and no frame counted: a recovery frame the encoder did not
  // code from its slot.
  bool code(NV_ENC_INPUT_PTR inputBuffer, NV_ENC_BUFFER_FORMAT format, uint32_t pitch, uint64_t ptsUs, std::vector<Frame>& output, NvencObservedInput input) {
    auto& api = state_->api; auto& slot = state_->slots[size_t(frameCount_ % state_->slots.size())];
    const bool forceIdr = frameCount_ == 0 || keyRequested_;
    // udp-media-v1 LOSS (reference_history.hpp): the slot this picture is marked into, and for
    // the answer to a LOSS the one slot it is coded from. An IDR answers any LOSS by itself.
    const auto mark = longTerm_ ? longTerm_->due(ptsUs, forceIdr) : std::nullopt;
    const auto from = forceIdr ? std::nullopt : recoverFrom_;
    recoverFrom_.reset();
    NV_ENC_PIC_PARAMS picture{}; picture.version = NV_ENC_PIC_PARAMS_VER; picture.inputBuffer = inputBuffer; picture.outputBitstream = slot.output;
    picture.completionEvent = slot.event; picture.inputWidth = uint32_t(width_); picture.inputHeight = uint32_t(height_); picture.inputPitch = pitch;
    picture.bufferFmt = format; picture.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
    picture.inputTimeStamp = ptsUs; picture.inputDuration = uint64_t(1000000 / fps_); picture.frameIdx = uint32_t(frameCount_ & UINT32_MAX);
    if (forceIdr) picture.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
    auto& longTerm = picture.codecPicParams.h264PicParams;
    if (mark) { longTerm.ltrMarkFrame = 1; longTerm.ltrMarkFrameIdx = *mark; }
    if (from) { longTerm.ltrUseFrames = 1; longTerm.ltrUseFrameBitmap = uint32_t(1) << *from; }
    state_->pictureSubmitted = state_->pictureMayBePending = true;
    const NVENCSTATUS submitted = api.nvEncEncodePicture(state_->encoder, &picture);
    // Queued/delayed pictures cannot be replayed honestly by this synchronous
    // facade. Reject them before publication and retry this same input on CPU.
    if (submitted == NV_ENC_ERR_NEED_MORE_INPUT) throw Failure(encoderGpuOutputContract, "GPU delayed a zero-reorder picture",
      failureDetail(EncoderGpuFailureSite::nvencNeedMoreInput, uint32_t(submitted)));
    requireNv(submitted, encoderGpuSubmissionFailed, "Submit GPU H264 picture", EncoderGpuFailureSite::nvencSubmit);
    if (state_->observation) state_->observation->submitted(input);
    const NvencOutputDeadline deadline{GetTickCount64()};
    const uint64_t waitStarted = state_->observation ? GetTickCount64() : 0;
    const DWORD wait = WaitForSingleObject(slot.event, deadline.remaining(GetTickCount64()));
    if (state_->observation) state_->observation->waited(waitStarted, GetTickCount64());
    if (wait != WAIT_OBJECT_0) throw Failure(encoderGpuOutputTimeout, "GPU H264 output did not complete before its deadline",
      observedFailure(EncoderGpuFailureSite::nvencOutputWait, wait));
    NV_ENC_LOCK_BITSTREAM encoded{};
    const auto locked = nvencLockOutputBounded(deadline, uint32_t(NV_ENC_SUCCESS), uint32_t(NV_ENC_ERR_LOCK_BUSY),
      [] { return GetTickCount64(); }, [&] {
        encoded = {}; encoded.version = NV_ENC_LOCK_BITSTREAM_VER; encoded.outputBitstream = slot.output; encoded.doNotWait = 1;
        return api.nvEncLockBitstream(state_->encoder, &encoded);
      }, [](uint32_t delay) { Sleep(delay); });
    if (locked.expired) throw Failure(encoderGpuOutputTimeout, "GPU H264 output lock did not complete before its deadline",
      observedFailure(EncoderGpuFailureSite::nvencOutputLock, locked.nativeStatus));
    requireNv(NVENCSTATUS(locked.nativeStatus), encoderGpuOutputContract, "Read GPU H264 output", EncoderGpuFailureSite::nvencOutputLock);
    Frame frame; const NvencLongTermOutput marking{encoded.ltrFrame != 0, encoded.ltrFrameIdx, encoded.ltrFrameBitmap}; bool honored = true;
    try {
      const auto metadata = nvencOutputMetadataFailure(encoded.bitstreamBufferPtr != nullptr,
        encoded.bitstreamSizeInBytes, encoderMaximumFrameBytes, encoded.outputTimeStamp, ptsUs, uint32_t(encoded.pictureType));
      if (metadata != NvencMetadataFailure::none) {
        const auto site = metadata == NvencMetadataFailure::buffer ? EncoderGpuFailureSite::nvencOutputBuffer :
          metadata == NvencMetadataFailure::timestamp ? EncoderGpuFailureSite::nvencOutputTimestamp : EncoderGpuFailureSite::nvencOutputPictureType;
        throw Failure(encoderGpuOutputContract, "GPU H264 output timestamp, type or size is invalid",
          failureDetail(site));
      }
      const auto bytes = std::span(static_cast<const uint8_t*>(encoded.bitstreamBufferPtr), size_t(encoded.bitstreamSizeInBytes));
      const auto unit = inspectAnnexB(bytes, encoderMaximumFrameBytes);
      if (!unit.valid)
        throw Failure(encoderGpuOutputContract, "GPU H264 output did not satisfy the Baseline, IDR and AnnexB contract",
          failureDetail(EncoderGpuFailureSite::nvencOutputAnnexB));
      if (forceIdr && !unit.idr) throw Failure(encoderGpuOutputContract, "GPU H264 forced IDR is missing",
        failureDetail(EncoderGpuFailureSite::nvencOutputForcedIdr));
      if (unit.idr && (!unit.sps || !unit.pps)) throw Failure(encoderGpuOutputContract, "GPU H264 IDR headers are missing",
        failureDetail(EncoderGpuFailureSite::nvencOutputHeaders));
      if (unit.sps && unit.spsProfile != 66) throw Failure(encoderGpuOutputContract, "GPU H264 Baseline profile is missing",
        failureDetail(EncoderGpuFailureSite::nvencOutputBaseline));
      honored = nvencRecoveryHonored(from, unit.idr, marking);
      // The level the encoder was opened at: its DPB holds what that level allows (widenReferences).
      if (unit.sps && !level_) { level_ = unit.spsLevel; info_.level = unit.spsLevel; }
      frame.bytes.assign(bytes.begin(), bytes.end()); frame.ptsUs = ptsUs; frame.key = unit.idr;
    } catch (...) { api.nvEncUnlockBitstream(state_->encoder, slot.output); throw; }
    requireNv(api.nvEncUnlockBitstream(state_->encoder, slot.output), encoderGpuOutputContract, "Release GPU H264 output", EncoderGpuFailureSite::nvencOutputUnlock);
    state_->pictureMayBePending = false;
    if (!honored) { if (state_->observation) state_->observation->output(); return false; }
    if (longTerm_) {
      // A mark the encoder did not make ends the use of that slot; a frame it marked is in it.
      const auto marked = nvencMarkedSlot(mark, marking);
      if (mark && !marked) longTerm_->refused(*mark);
      longTerm_->encoded(ptsUs, frame.key, marked);
    }
    output.push_back(std::move(frame));
    if (state_->observation) state_->observation->output();
    // GPU inventory and successful initialization alone never set this flag.
    info_.hardwareVerified = true; havePts_ = true; lastPts_ = ptsUs; ++frameCount_; keyRequested_ = false;
    if (pacedAfterFirst_) setFrameRate(*pacedAfterFirst_);
    return true;
  }
 public:
  // The next picture is a P-frame coded only from a long-term reference frame the client
  // holds (submit). False when no slot holds one: the caller asks for an IDR.
  bool recover(uint64_t lastGood) override {
    recoverFrom_ = longTerm_ ? longTerm_->recover(lastGood) : std::nullopt;
    return recoverFrom_.has_value();
  }
  // Long-term references through a reconfiguration that resets the encoder at an IDR (NVIDIA
  // lists GOP, sync mode, maximum size and PTD as what cannot change). A refusal keeps the
  // running configuration: every LOSS then costs an IDR.
  bool widenReferences() override {
    const int forced = nvenctesting::longTermSlots.load();
    const int slots = forced ? forced : nvencLongTermSlots(caps_, level_, width_, height_);
    if (longTerm_ || longTermEnded_ || slots <= 0) return false;
    auto next = config_; nvencStreamingConfig(next, paced_, bitrate_, slots);
    NV_ENC_RECONFIGURE_PARAMS request{}; request.version = NV_ENC_RECONFIGURE_PARAMS_VER; request.reInitEncodeParams = init_; request.reInitEncodeParams.encodeConfig = &next;
    request.resetEncoder = 1; request.forceIDR = 1;
    if (state_->api.nvEncReconfigureEncoder(state_->encoder, &request) != NV_ENC_SUCCESS) return false;
    config_ = next; init_.encodeConfig = &config_; keyRequested_ = true;
    longTerm_.emplace(size_t(slots));
    return true;
  }
  void finish(std::vector<Frame>&) override { /* Every accepted input already produced its exact output. */ }
  bool setBitrate(int bitrate) override {
    if (bitrate == bitrate_) return true;
    if (!dynamicBitrate_ || bitrate < encoderMinimumBitrate || bitrate > encoderMaximumBitrate) return false;
    auto next = config_; nvencRate(next, bitrate, paced_);
    NV_ENC_RECONFIGURE_PARAMS request{}; request.version = NV_ENC_RECONFIGURE_PARAMS_VER; request.reInitEncodeParams = init_; request.reInitEncodeParams.encodeConfig = &next;
    const auto status = state_->api.nvEncReconfigureEncoder(state_->encoder, &request);
    requireNv(status, encoderGpuReconfigureFailed, "Reconfigure GPU H264 bitrate", EncoderGpuFailureSite::nvencReconfigure);
    config_ = next; init_.encodeConfig = &config_; bitrate_ = bitrate; return true;
  }
  // The frame rate and the one-frame VBV of the rate control follow the paced rate, live: no
  // reset, no IDR (measured on a Tesla P40: opened at 144 and paced at 72, 8 Mbps came out
  // as 3.7 Mbps at QP 50 untold and as 7.0 Mbps at QP 42 told). A refusal changes nothing.
  // Told before its first picture, the encoder is told after it: of the reconfigurations made
  // before any picture one of fourteen left the rate control as it was (the same P40; the
  // call reported success), and none of those made while it streamed did.
  bool setFrameRate(int paced) override {
    if (paced < 1 || paced > fps_) return false;
    if (!frameCount_) { if (!dynamicBitrate_) return false; pacedAfterFirst_ = paced; return true; }
    pacedAfterFirst_.reset();
    if (paced == paced_) return true;
    auto next = config_; nvencRate(next, bitrate_, paced);
    NV_ENC_RECONFIGURE_PARAMS request{}; request.version = NV_ENC_RECONFIGURE_PARAMS_VER; request.reInitEncodeParams = init_; request.reInitEncodeParams.encodeConfig = &next;
    request.reInitEncodeParams.frameRateNum = uint32_t(paced);
    if (!dynamicBitrate_ || state_->api.nvEncReconfigureEncoder(state_->encoder, &request) != NV_ENC_SUCCESS) return false;
    config_ = next; init_.encodeConfig = &config_; init_.frameRateNum = uint32_t(paced); paced_ = paced; return true;
  }
  int reportedBitrate() const override { return bitrate_; }
  EncoderTuning reportedTuning() const override { return {}; }
  void requestKeyFrame() override { keyRequested_ = true; }
  EncoderHardwareInfo hardwareInfo() const override { return info_; }
 private:
  std::unique_ptr<State> state_;
  int width_, height_, fps_, bitrate_;
  int paced_ = 0;  // the rate the capture paces frames at (setFrameRate), fps_ until told
  std::optional<int> pacedAfterFirst_;  // told before the first picture
  bool dynamicBitrate_ = false, keyRequested_ = false, havePts_ = false, sharedDevice_ = false, textureInput_ = false, longTermEnded_ = false;
  uint8_t level_ = 0;  // level_idc of the first SPS
  NvencCaps caps_;
  std::optional<LongTermReferences> longTerm_;  // only once a client sent a LOSS (widenReferences)
  std::optional<uint32_t> recoverFrom_;         // the slot the next picture answers a LOSS from
  uint64_t frameCount_ = 0, lastPts_ = 0;
  NV_ENC_CONFIG config_{};
  NV_ENC_INITIALIZE_PARAMS init_{};
  EncoderHardwareInfo info_;
};
}
std::unique_ptr<EncoderImplementation> createNvencEncoder(int width, int height, int fps, int bitrate, const Adapter& adapter, ID3D11Device* sharedDevice) {
  return std::make_unique<NvencEncoder>(width, height, fps, bitrate, adapter, sharedDevice);
}
}
