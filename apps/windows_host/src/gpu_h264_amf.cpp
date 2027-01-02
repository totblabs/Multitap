// Multitap implementation against AMD's unmodified MIT public API declarations.
// No AMF sample implementation, SDK runtime, FFmpeg or driver is redistributed.
#include "gpu_h264.hpp"
#include "gpu_h264_amf_policy.hpp"
#include "gpu_h264_amf_testing.hpp"
#include "owned_output_size.hpp"
#include <core/Factory.h>
#include <components/VideoEncoderVCE.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <utility>

namespace host::gpu {
namespace {
// Of this process: streams, the encoder opened ahead and a retry ask on threads of their own.
std::mutex learnedMutex;
amf_detail::CardMemory learned;
}
namespace amftesting {
std::atomic<::amf::AMFFactory*> factory{nullptr};
void forget() { std::lock_guard lock(learnedMutex); learned = {}; }
}
HMODULE keptLibrary(const wchar_t* name, DWORD& error) noexcept {
  const HMODULE module = LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!module) { error = GetLastError(); return nullptr; }
  error = 0; HMODULE kept = nullptr;
  (void)GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(module), &kept);
  return module;
}
void forgetAdapterFailures(uint64_t luid) { std::lock_guard lock(learnedMutex); learned.forget(luid); }
namespace {
using amf_detail::Ask;
using amf_detail::Holds;
using amf_detail::Need;
using amf_detail::OutputFault;
using amf_detail::Verdict;
using amf_detail::askRecord;
using Site = EncoderGpuFailureSite;
static_assert(amfRateNotAsked == askRecord(Ask::frameRate, 0));
static_assert(amf_detail::resultDenied == AMF_ACCESS_DENIED && amf_detail::resultInvalid == AMF_INVALID_ARG && amf_detail::resultRange == AMF_OUT_OF_RANGE &&
  amf_detail::resultMemory == AMF_OUT_OF_MEMORY && amf_detail::resultNoInterface == AMF_NO_INTERFACE && amf_detail::resultNotImplemented == AMF_NOT_IMPLEMENTED &&
  amf_detail::resultNotSupported == AMF_NOT_SUPPORTED && amf_detail::resultNotFound == AMF_NOT_FOUND && amf_detail::resultNoDevice == AMF_NO_DEVICE &&
  amf_detail::resultDirectX == AMF_DIRECTX_FAILED && AMF_OK == 0 && AMF_NEED_MORE_INPUT < 100, "gpu_h264_amf_policy.hpp names AMF_RESULT by number");
// The stream's code for an AMF_RESULT, and the record's detail beside it.
Failure failed(AMF_RESULT result, uint32_t code, const char* operation, Site site, uint32_t native) {
  if (result == AMF_OUT_OF_MEMORY) code = encoderGpuAllocationFailed;
  else if (result == AMF_NO_DEVICE || result == AMF_DIRECTX_FAILED) code = encoderGpuDeviceLost;
  return Failure(code, operation, failureDetail(site, native));
}
void requireAmf(AMF_RESULT result, uint32_t code, const char* operation, Site site, uint32_t number = 0) {
  if (result != AMF_OK) throw failed(result, code, operation, site, number * 100 + uint32_t(result));
}
Failure fault(OutputFault why, const char* operation) { return Failure(encoderGpuOutputContract, operation, failureDetail(Site::amfOutput, uint32_t(why))); }
template<class Function> Function exported(HMODULE module, const char* name) {
  const FARPROC address = GetProcAddress(module, name);
  if (!address) throw Failure(encoderGpuApiUnsupported, "AMF API entry unavailable", failureDetail(Site::amfLibrary, GetLastError()));
  static_assert(sizeof(Function) == sizeof(address));
  Function result; std::memcpy(&result, &address, sizeof(result)); return result;
}
// A runtime keeps a value in the property's own type, which need not be the one it was set in (AMD's public
// PropertyStorageExImpl converts it): a flag and a number are compared as numbers.
std::optional<amf_int64> number(const amf::AMFVariantStruct& value) {
  if (value.type == amf::AMF_VARIANT_INT64) return value.int64Value;
  if (value.type == amf::AMF_VARIANT_BOOL) return value.boolValue ? 1 : 0;
  return {};
}
std::optional<amf_int64> read(amf::AMFPropertyStorage* object, const wchar_t* name) {
  amf::AMFVariant value;
  if (!object || object->GetProperty(name, static_cast<amf::AMFVariantStruct*>(&value)) != AMF_OK) return {};
  return number(value);
}
Holds holds(amf::AMFPropertyStorage* object, Ask ask, const wchar_t* name, const amf::AMFVariantStruct& wanted) {
  amf::AMFVariant held;
  if (object->GetProperty(name, static_cast<amf::AMFVariantStruct*>(&held)) != AMF_OK) return Holds::unknown;
  const auto same = [](bool equal) { return equal ? Holds::asked : Holds::other; };
  // The picture may be held in whole blocks of the card; its SPS says how much of them is the picture (checkStream).
  const auto blocks = [](amf_int32 actual, amf_int32 asked) { return actual >= asked && actual - asked < 64; };
  if (wanted.type == amf::AMF_VARIANT_SIZE) return held.type != wanted.type ? Holds::unknown : same(blocks(held.sizeValue.width, wanted.sizeValue.width) && blocks(held.sizeValue.height, wanted.sizeValue.height));
  if (wanted.type == amf::AMF_VARIANT_RATE) return held.type != wanted.type ? Holds::unknown : same(held.rateValue.den && uint64_t(held.rateValue.num) * wanted.rateValue.den == uint64_t(wanted.rateValue.num) * held.rateValue.den);
  const auto asked = number(wanted), actual = number(held);
  if (!asked || !actual) return Holds::unknown;
  // The level is raised by the encoder to the one the picture needs, and the two Baseline profiles are one in the SPS.
  if (ask == Ask::profileLevel) return same(*actual >= *asked);
  const auto baseline = [](amf_int64 value) { return value == AMF_VIDEO_ENCODER_PROFILE_BASELINE || value == AMF_VIDEO_ENCODER_PROFILE_CONSTRAINED_BASELINE; };
  if (ask == Ask::profile && baseline(*asked)) return same(baseline(*actual));
  // A rate may be kept in the card's own steps.
  if (ask == Ask::targetBitrate || ask == Ask::peakBitrate || ask == Ask::vbvBuffer || ask == Ask::maximumPicture) return same(std::abs(*actual - *asked) <= *asked / 50);
  return same(*actual == *asked);
}
void sameAdapter(ID3D11Device* device, const Adapter& selected) {
  if (!device) throw Failure(encoderGpuAdapterUnavailable, "AMF D3D11 device is unavailable");
  if (amftesting::factory.load()) return;
  Com<IDXGIDevice> dxgi; Com<IDXGIAdapter> adapter;
  if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) || FAILED(dxgi->GetAdapter(&adapter)))
    throw Failure(encoderGpuAdapterUnavailable, "AMF device adapter identity unavailable");
  DXGI_ADAPTER_DESC actual{};
  if (FAILED(adapter->GetDesc(&actual))) throw Failure(encoderGpuAdapterUnavailable, "AMF device adapter identity unavailable");
  const uint64_t luid = (uint64_t(uint32_t(actual.AdapterLuid.HighPart)) << 32) | actual.AdapterLuid.LowPart;
  if (luid != selected.luid || actual.VendorId != selected.vendorId || actual.DeviceId != selected.deviceId)
    throw Failure(encoderGpuAdapterUnavailable, "AMF did not retain the selected physical adapter");
}
struct State {
  amf::AMFFactory* factory = nullptr; // Factory singleton has no Acquire/Release.
  amf::AMFContextPtr context;
  amf::AMFComponentPtr encoder;
  Com<ID3D11Device> device;
  Com<ID3D11DeviceContext> deviceContext;
  // The textures of the pictures in the encoder (textureSurface): AMD does not say that a surface made of a texture holds
  // it, and its samples, FFmpeg and OBS keep the texture themselves until the picture's output is there. One is under way
  // at a time; what an error leaves here goes after the encoder and the context are closed.
  std::vector<Com<ID3D11Texture2D>> lent;
  // Sleep(1) is up to 15.6 ms on Windows' default timer: as long as a whole picture at 60 a second.
  HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
  void pause() const {
    LARGE_INTEGER due{}; due.QuadPart = -5000;  // half a millisecond
    if (!timer || !SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) || WaitForSingleObject(timer, 100) != WAIT_OBJECT_0) Sleep(1);
  }
  void closeEncoder() { if (encoder) { encoder->Terminate(); encoder.Release(); } }
  ~State() {
    // Driver Terminate/Release cannot be promised bounded by an application
    // timer. outputDeadlineMs bounds output polling, not arbitrary driver calls.
    closeEncoder();
    if (context) { context->Terminate(); context.Release(); }
    lent.clear();
    deviceContext.Reset(); device.Reset(); factory = nullptr;
    if (timer) CloseHandle(timer);
  }
};
bool onAdapter(ID3D11Device* device, const Adapter& selected) { try { sameAdapter(device, selected); return true; } catch (...) { return false; } }
Com<IDXGIAdapter1> adapterOf(const Adapter& adapter) {
  Com<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) throw Failure(encoderGpuAdapterUnavailable, "AMD adapter inventory unavailable");
  for (UINT ordinal = 0; ordinal < 256; ++ordinal) {
    Com<IDXGIAdapter1> candidate;
    const HRESULT found = factory->EnumAdapters1(ordinal, &candidate);
    if (found == DXGI_ERROR_NOT_FOUND) break;
    if (FAILED(found)) throw Failure(encoderGpuAdapterUnavailable, "AMD adapter inventory failed");
    DXGI_ADAPTER_DESC1 actual{};
    if (FAILED(candidate->GetDesc1(&actual))) continue;
    const uint64_t luid = (uint64_t(uint32_t(actual.AdapterLuid.HighPart)) << 32) | actual.AdapterLuid.LowPart;
    if (luid == adapter.luid && actual.VendorId == adapter.vendorId && actual.DeviceId == adapter.deviceId && !(actual.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) return candidate;
  }
  throw Failure(encoderGpuAdapterUnavailable, "Selected AMD adapter disappeared");
}
// gpu-capture-v1 for AMF: opened on the capture's own device (`shared`), the capture's NV12 picture
// is copied on the GPU into a new NV12 texture that AMF wraps (CreateSurfaceFromDX11Native) instead of being read
// back to the CPU and uploaded again. Every encode is synchronous (its output is awaited), so the texture is free
// when encode returns, and until then it is held here (State::lent). A device AMF refuses opens the encoder on its own
// device (ask), and a copy, a wrap or a texture the encoder does not take ends texture input for this encoder: the same
// picture's bytes go the upload path.
// This route has not run on an AMD GPU (none was available); the same texture route of the Intel MFT is measured
// on an NVIDIA GPU (MultitapHostMftTextureTest).
// amf-open-v1: which setting the stream cannot do without, and what every refusal means: gpu_h264_amf_policy.hpp. What
// the encoder then is, is read from it after Init and from the SPS of its pictures, not from what was asked. It keeps one
// reference and no long-term one (recover() stays false), so a lost picture is answered by an IDR, as by any encoder
// without long-term references (Encoder::recover, media.hpp).
class AmfEncoder final : public EncoderImplementation {
 public:
  AmfEncoder(int width, int height, int fps, int bitrate, const Adapter& adapter, ID3D11Device* shared)
      : state_(std::make_unique<State>()), width_(width), height_(height), fps_(fps), bitrate_(bitrate), paced_(fps) {
    static_assert(sizeof(void*) == 8, "The installed AMF runtime path is64bit only");
    if (adapter.vendorId != 0x1002) throw Failure(encoderGpuVendorUnsupported, "Selected adapter is not an AMD GPU");
    if (width < 16 || height < 16 || fps < 1 || fps > amf_detail::highestRate || bitrate < encoderMinimumBitrate || bitrate > encoderMaximumBitrate ||
        !checkedFrameLayout(uint64_t(width), uint64_t(height))) throw Failure(encoderGpuCapabilityUnsupported, "AMF input representation is invalid");
    validateFrameMemory(width, height, 0, 12);
    auto* const injected = amftesting::factory.load();
    Com<IDXGIAdapter1> selected;
    if (!injected) selected = adapterOf(adapter);
    if (shared && onAdapter(shared, adapter)) {
      // Capture and encode run on one thread; WGC and AMF's own threads use the device too.
      state_->device = shared; shared->GetImmediateContext(&state_->deviceContext);
      Com<ID3D11Multithread> protection;
      if (SUCCEEDED(state_->device.As(&protection))) protection->SetMultithreadProtected(TRUE);
      textureInput_ = true;
    } else {
      const HRESULT created = D3D11CreateDevice(selected.Get(), injected ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        nullptr, 0, D3D11_SDK_VERSION, &state_->device, nullptr, &state_->deviceContext);
      if (FAILED(created)) throw Failure(encoderGpuInitializationFailed, "Selected AMD D3D11 device could not be created", failureDetail(Site::amfDevice, uint32_t(created)));
    }
    sameAdapter(state_->device.Get(), adapter);
    openRuntime(injected);
    requireAmf(state_->factory->CreateContext(&state_->context), encoderGpuInitializationFailed, "AMF context creation failed", Site::amfContext, 3);
    if (!state_->context) throw Failure(encoderGpuInitializationFailed, "AMF context unavailable", failureDetail(Site::amfContext, 300));
    requireAmf(state_->context->InitDX11(state_->device.Get(), amf::AMF_DX11_0), encoderGpuInitializationFailed, "AMF selected-device initialization failed", Site::amfContext, 4);
    sameAdapter(static_cast<ID3D11Device*>(state_->context->GetDX11Device(amf::AMF_DX11_0)), adapter);
    openEncoder();
    info_.initialized = true; info_.adapterLuid = adapter.luid; info_.vendorId = adapter.vendorId; info_.deviceId = adapter.deviceId;
    info_.adapterName = adapter.description.size() <= 512 ? adapter.description : std::string{};
  }
  void encode(const uint8_t* nv12, uint64_t ptsUs, std::vector<Frame>& output) override {
    const auto timing = amf_detail::timing(ptsUs, uint32_t(fps_), havePts_, lastPts_);
    if (!nv12 || !timing || frameCount_ == UINT64_MAX) throw Failure(encoderGpuOutputContract, "AMF input timestamp is invalid");
    checkDevice();
    amf::AMFSurfacePtr surface;
    requireAmf(state_->context->AllocSurface(amf::AMF_MEMORY_HOST, amf::AMF_SURFACE_NV12, width_, height_, &surface), encoderGpuAllocationFailed, "Allocate AMD NV12 upload surface", Site::amfInput);
    if (!surface || surface->GetFormat() != amf::AMF_SURFACE_NV12 || surface->GetMemoryType() != amf::AMF_MEMORY_HOST || surface->GetPlanesCount() != 2)
      throw Failure(encoderGpuOutputContract, "AMF NV12 host surface is invalid", failureDetail(Site::amfInput));
    auto* y = surface->GetPlane(amf::AMF_PLANE_Y); auto* uv = surface->GetPlane(amf::AMF_PLANE_UV);
    const auto yLayout = plane(y, uint32_t(width_), uint32_t(height_), 1), uvLayout = plane(uv, uint32_t(width_ / 2), uint32_t(height_ / 2), 2);
    MEMORYSTATUSEX memory{}; memory.dwLength = sizeof(memory);
    if (!yLayout || !uvLayout || !GlobalMemoryStatusEx(&memory) || !amf_detail::planesFit(*yLayout, *uvLayout, std::min(memory.ullAvailPhys, memory.ullAvailVirtual)))
      throw Failure(encoderGpuAllocationFailed, "AMF padded NV12 allocation exceeds available memory", failureDetail(Site::amfInput));
    const auto source = checkedFrameLayout(uint64_t(width_), uint64_t(height_));
    if (!source) throw Failure(encoderGpuOutputContract, "AMF source NV12 layout is invalid");
    const size_t yBytes = size_t(width_) * size_t(height_);
    if (yBytes > source->nv12Bytes || source->nv12Bytes - yBytes != yBytes / 2) throw Failure(encoderGpuOutputContract, "AMF source NV12 span is invalid");
    copyPlane(y, *yLayout, nv12, size_t(width_)); copyPlane(uv, *uvLayout, nv12 + yBytes, size_t(width_));
    requireAmf(surface->Convert(amf::AMF_MEMORY_DX11), encoderGpuSubmissionFailed, "Upload NV12 to selected AMD D3D11 device", Site::amfInput);
    if (surface->GetMemoryType() != amf::AMF_MEMORY_DX11 || surface->GetFormat() != amf::AMF_SURFACE_NV12) throw Failure(encoderGpuOutputContract, "AMF did not produce native DX11 NV12 input", failureDetail(Site::amfInput));
    const AMF_RESULT offered = offer(surface, *timing);
    if (!took(offered)) { checkDevice(); throw failed(offered, encoderGpuSubmissionFailed, "Submit AMD H264 picture", Site::amfSubmit, uint32_t(offered)); }
    collect(*timing, ptsUs, offered == AMF_NEED_MORE_INPUT, output);
  }
  void encodePicture(const EncoderPicture& picture, uint64_t ptsUs, std::vector<Frame>& output) override {
    if (!picture.texture || !textureInput_ || !onDevice(picture.texture)) { EncoderImplementation::encodePicture(picture, ptsUs, output); return; }
    const auto timing = amf_detail::timing(ptsUs, uint32_t(fps_), havePts_, lastPts_);
    if (!timing || frameCount_ == UINT64_MAX) throw Failure(encoderGpuOutputContract, "AMF input timestamp is invalid");
    checkDevice();
    amf::AMFSurfacePtr surface; AMF_RESULT offered = AMF_FAIL; const size_t lent = state_->lent.size();
    try { surface = textureSurface(picture.texture); offered = offer(surface, *timing); } catch (...) { }
    // Nothing of this picture is in the encoder yet: it goes again as bytes, and so does every later one.
    if (!took(offered)) { checkDevice(); textureInput_ = false; surface.Release(); state_->lent.resize(lent); EncoderImplementation::encodePicture(picture, ptsUs, output); return; }
    collect(*timing, ptsUs, offered == AMF_NEED_MORE_INPUT, output);
    // Its output is here: the surface goes, and the texture after it. A picture that failed keeps its texture until the
    // encoder is closed, which may still have it.
    surface.Release(); state_->lent.resize(lent);
  }
  ID3D11Device* textureDevice() const override { return textureInput_ ? state_->device.Get() : nullptr; }
 private:
  bool onDevice(ID3D11Texture2D* texture) const { Com<ID3D11Device> owner; texture->GetDevice(&owner); return owner.Get() == state_->device.Get(); }
  // The capture's NV12 picture, copied on the GPU into a new plain NV12 texture that AMF wraps. The caller lets the texture
  // go (State::lent) after the surface.
  amf::AMFSurfacePtr textureSurface(ID3D11Texture2D* picture) {
    D3D11_TEXTURE2D_DESC source{}; picture->GetDesc(&source);
    if (source.Format != DXGI_FORMAT_NV12 || source.Width != UINT(width_) || source.Height != UINT(height_) || source.ArraySize != 1 || source.SampleDesc.Count != 1 || source.MipLevels != 1)
      throw Failure(encoderGpuOutputContract, "GPU NV12 picture does not match the AMD encoder");
    D3D11_TEXTURE2D_DESC description{}; description.Width = UINT(width_); description.Height = UINT(height_); description.MipLevels = 1; description.ArraySize = 1;
    description.Format = DXGI_FORMAT_NV12; description.SampleDesc.Count = 1; description.Usage = D3D11_USAGE_DEFAULT;
    description.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    Com<ID3D11Texture2D> texture;
    if (FAILED(state_->device->CreateTexture2D(&description, nullptr, &texture))) {
      description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      if (FAILED(state_->device->CreateTexture2D(&description, nullptr, &texture))) throw Failure(encoderGpuAllocationFailed, "Allocate AMD NV12 input texture");
    }
    state_->deviceContext->CopyResource(texture.Get(), picture);
    checkDevice();
    state_->lent.push_back(texture);
    amf::AMFSurfacePtr surface;
    requireAmf(state_->context->CreateSurfaceFromDX11Native(texture.Get(), &surface, nullptr), encoderGpuSubmissionFailed, "Wrap GPU NV12 picture for AMD", Site::amfInput);
    if (!surface || surface->GetMemoryType() != amf::AMF_MEMORY_DX11 || surface->GetFormat() != amf::AMF_SURFACE_NV12) throw Failure(encoderGpuOutputContract, "AMF did not wrap native DX11 NV12 input");
    return surface;
  }
  static bool took(AMF_RESULT offered) { return offered == AMF_OK || offered == AMF_NEED_MORE_INPUT; }
  // Gives one picture to the encoder; what it says to it is the caller's to judge.
  AMF_RESULT offer(amf::AMFSurfacePtr& surface, const amf_detail::Timing& timing) {
    surface->SetPts(timing.pts); surface->SetDuration(timing.duration); surface->SetFrameType(amf::AMF_FRAME_PROGRESSIVE);
    forcedIdr_ = frameCount_ == 0 || keyRequested_ || frameCount_ % (uint64_t(fps_) * 60) == 0;
    const auto put = [&](Ask ask, const wchar_t* name, const amf::AMFVariant& value, bool needed) {
      const AMF_RESULT result = surface->SetProperty(name, static_cast<const amf::AMFVariantStruct&>(value));
      if (result != AMF_OK && (needed || amf_detail::endsEverything(result)))
        throw failed(result, encoderGpuSubmissionFailed, "AMD H264 picture setting was refused", Site::amfSubmit, askRecord(ask, result));
    };
    // The first picture is an IDR whatever is asked; a later one answers a lost picture and has to be one. Parameter sets
    // that are not inserted are put before the IDR below.
    put(Ask::pictureType, AMF_VIDEO_ENCODER_FORCE_PICTURE_TYPE, amf::AMFVariant(amf_int64(forcedIdr_ ? AMF_VIDEO_ENCODER_PICTURE_TYPE_IDR : AMF_VIDEO_ENCODER_PICTURE_TYPE_P)), forcedIdr_ && frameCount_);
    put(Ask::insertSps, AMF_VIDEO_ENCODER_INSERT_SPS, amf::AMFVariant(forcedIdr_), false);
    put(Ask::insertPps, AMF_VIDEO_ENCODER_INSERT_PPS, amf::AMFVariant(forcedIdr_), false);
    return state_->encoder->SubmitInput(surface);
  }
  // Waits for the picture's own output and checks it. `late`: the encoder said it wants more pictures first.
  void collect(const amf_detail::Timing& timing, uint64_t ptsUs, bool late, std::vector<Frame>& output) {
    amf::AMFDataPtr data; const auto deadline = Clock::now() + std::chrono::milliseconds(amf_detail::outputDeadlineMs(!frameCount_));
    for (;;) {
      checkDevice();
      const AMF_RESULT result = state_->encoder->QueryOutput(&data);
      if (data) break;
      if (result != AMF_REPEAT && result != AMF_OK && result != AMF_NEED_MORE_INPUT) { checkDevice(); requireAmf(result, encoderGpuOutputContract, "AMD H264 output query failed", Site::amfOutputWait); }
      if (Clock::now() >= deadline) {
        const char* const what = late ? "AMF delayed a zero-reorder picture" : "AMD H264 output did not complete before its deadline";
        const uint32_t code = late ? encoderGpuOutputContract : encoderGpuOutputTimeout;
        auto why = late ? failureDetail(Site::amfOutput, uint32_t(OutputFault::delayed)) : failureDetail(Site::amfOutputWait);
        // From a card that has never given one it is no busy moment: the stream does not stand for it again.
        if (!frameCount_) { std::lock_guard lock(learnedMutex); why.lasting = learned.silent(info_.adapterLuid, {code, why.site, why.nativeStatus}, !state_->lent.empty()); }
        throw Failure(code, what, why);
      }
      state_->pause();
    }
    amf::AMFBufferPtr buffer(data);
    if (!buffer || buffer->GetPts() != timing.pts) throw fault(OutputFault::timestamp, "AMF output timestamp or type is invalid");
    if (!buffer->GetSize() || buffer->GetSize() > encoderMaximumFrameBytes) throw fault(OutputFault::size, "AMF output size is invalid");
    requireAmf(buffer->Convert(amf::AMF_MEMORY_HOST), encoderGpuOutputContract, "Read AMD H264 host bitstream", Site::amfOutputWait);
    if (!buffer->GetNative()) throw fault(OutputFault::memory, "AMF output has no bytes");
    // Said to be a B picture it is refused. Where the type is not said, the stream itself is what counts.
    if (read(buffer, AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE) == amf_int64(AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE_B)) throw fault(OutputFault::pictureType, "AMF output is not a zero-reorder H264 picture");
    const auto* bytes = static_cast<const uint8_t*>(buffer->GetNative());
    Frame frame; frame.bytes.assign(bytes, bytes + size_t(buffer->GetSize())); frame.ptsUs = ptsUs;
    frame.key = checkStream(frame.bytes);
    if (asksForMore_) {
      amf::AMFDataPtr extra; (void)state_->encoder->QueryOutput(&extra);
      if (extra) throw fault(OutputFault::additional, "AMF produced an unexpected additional picture");
    }
    output.push_back(std::move(frame));
    if (!frameCount_) { std::lock_guard lock(learnedMutex); learned.gave(info_.adapterLuid); }
    // Actual validated bytes, not inventory/API initialization, establish this.
    info_.hardwareVerified = true; havePts_ = true; lastPts_ = ptsUs; ++frameCount_; keyRequested_ = false;
  }
  // The contract of every Host stream: Baseline Annex B of this size, the forced IDR an IDR, SPS and PPS before each, and
  // the colours the pictures have. True: an IDR.
  bool checkStream(std::vector<uint8_t>& bytes) {
    auto unit = inspectAnnexB(bytes, encoderMaximumFrameBytes);
    if (!unit.valid) throw fault(OutputFault::stream, "AMD H264 output is no AnnexB picture");
    if (forcedIdr_ && !unit.idr) throw fault(OutputFault::notIdr, "AMD H264 output is not the IDR that was asked for");
    if (unit.idr && (!unit.sps || !unit.pps)) {
      if (headers_.empty()) throw fault(OutputFault::headers, "AMD H264 IDR has no parameter sets");
      bytes.insert(bytes.begin(), headers_.begin(), headers_.end()); facts_ |= amf_detail::factOwnHeaders;
      unit = inspectAnnexB(bytes, encoderMaximumFrameBytes);
      if (!unit.valid || !unit.sps || !unit.pps) throw fault(OutputFault::headers, "AMD H264 parameter sets do not match its IDR");
    }
    if (!unit.sps) return unit.idr;
    if (unit.spsProfile != 66) throw fault(OutputFault::profile, "AMD H264 output is not Baseline");
    const auto place = amf_detail::findSps(bytes);
    const auto sps = place ? amf_detail::readSps(place->payload) : std::nullopt;
    if (!sps) throw fault(OutputFault::stream, "AMD H264 SPS cannot be read");
    if (!sps->progressive) throw fault(OutputFault::interlaced, "AMD H264 output is interlaced");
    if (sps->width != uint32_t(width_) || sps->height != uint32_t(height_)) throw fault(OutputFault::dimensions, "AMD H264 output has another picture size");
    if (!amf_detail::coloursAsCoded(*sps)) {
      auto corrected = amf_detail::describedAsCoded(bytes);
      if (!corrected) throw fault(OutputFault::stream, "AMD H264 SPS cannot be corrected");
      bytes = std::move(*corrected); facts_ |= amf_detail::factOwnColours;
    }
    // What the encoder announces, not what it was asked for, bounds a later bitrate and is told.
    if (const auto level = amf_detail::levelOf(sps->level)) level_ = *level;
    if (!info_.level) {
      info_.level = sps->level;
      if (sps->matrixBit) facts_ |= amf_detail::factColoursSaid;
      if (textureInput_) facts_ |= amf_detail::factTexture;
      info_.opening.facts = amf_detail::openingFacts(*sps, facts_);
    }
    return unit.idr;
  }
 public:
  void finish(std::vector<Frame>&) override { /* Each accepted input already produced exactly its own output. */ }
  bool setBitrate(int bitrate) override {
    if (bitrate < encoderMinimumBitrate || bitrate > encoderMaximumBitrate) return false;
    // Above the stream's level or the GPU's maximum the stream runs at that bound (levelBoundedRate).
    const int applied = int(bounded(uint64_t(bitrate)));
    if (applied == bitrate_) return true;
    checkDevice(); changeRate(applied, paced_); bitrate_ = applied; return true;
  }
  // The target the encoder holds, in the terms it was given: its own figure is higher while fewer pictures are paced.
  int reportedBitrate() const override {
    const auto held = read(state_->encoder, AMF_VIDEO_ENCODER_TARGET_BITRATE);
    if (!held) return 0;
    const amf_int64 value = *held == told_ && wholeShare() ? bitrate_ : *held * paced_ / fps_;
    return value >= encoderMinimumBitrate && value <= encoderMaximumBitrate ? int(value) : 0;
  }
  // False also where the level or the card's maximum leaves a picture less than its share at this pace (openingLevel has
  // room down to 30 a second): it then gets what there is.
  bool setFrameRate(int paced) override {
    paced = std::clamp(paced, 1, fps_);
    if (paced == paced_) return wholeShare();
    const int before = paced_;
    try { changeRate(bitrate_, paced); paced_ = paced; return wholeShare(); }
    catch (...) { try { changeRate(bitrate_, before); } catch (...) { } return false; }
  }
  EncoderTuning reportedTuning() const override { return {}; }
  void requestKeyFrame() override { keyRequested_ = true; }
  EncoderHardwareInfo hardwareInfo() const override { return info_; }
 private:
  void openRuntime(amf::AMFFactory* injected) {
    if (injected) { state_->factory = injected; return; }
    DWORD error = 0; const HMODULE runtime = keptLibrary(L"amfrt64.dll", error);
    if (!runtime) throw Failure(encoderGpuDriverUnavailable, "Installed AMD AMF runtime is unavailable", failureDetail(Site::amfLibrary, error));
    amf_uint64 version = 0;
    requireAmf(exported<AMFQueryVersion_Fn>(runtime, AMF_QUERY_VERSION_FUNCTION_NAME)(&version), encoderGpuApiUnsupported, "AMF runtime version query failed", Site::amfContext, 1);
    if (version < AMF_FULL_VERSION) throw Failure(encoderGpuApiUnsupported, "Installed AMF runtime predates the pinned API",
      failureDetail(Site::amfVersion, uint32_t(std::min<uint64_t>(AMF_GET_MAJOR_VERSION(version), 255) << 24 | std::min<uint64_t>(AMF_GET_MINOR_VERSION(version), 255) << 16 | AMF_GET_SUBMINOR_VERSION(version))));
    requireAmf(exported<AMFInit_Fn>(runtime, AMF_INIT_FUNCTION_NAME)(AMF_FULL_VERSION, &state_->factory), encoderGpuApiUnsupported, "AMF API initialization failed", Site::amfContext, 2);
    if (!state_->factory) throw Failure(encoderGpuApiUnsupported, "AMF did not return its factory", failureDetail(Site::amfContext, 200));
  }
  // Ultra low latency is the usage for a stream like this one. From driver 23.7.1 on, cards before RDNA did not initialize
  // an H.264 encoder with it (AMF issue 410); AMD's answer there, and what Sunshine does, is another usage. So a driver
  // that refuses it, a setting the stream needs, or Init is asked once more with low latency; every setting whose default
  // follows from the usage is set here anyway. Init does not say what it did not like, so where it fails again the last
  // question is for the settings alone that the stream needs. The first failure is the one that is told: in the 255 row
  // where none opens, and as the first refusal in the 254 row of one that did.
  void openEncoder() {
    struct Question { amf_int64 usage; bool needed; };
    std::optional<Failure> first;
    for (const auto& question : {Question{AMF_VIDEO_ENCODER_USAGE_ULTRA_LOW_LATENCY, false}, Question{AMF_VIDEO_ENCODER_USAGE_LOW_LATENCY, false}, Question{AMF_VIDEO_ENCODER_USAGE_LOW_LATENCY, true}}) {
      try {
        info_.opening = {}; facts_ = 0; settings_.clear(); neededOnly_ = question.needed;
        if (first) {
          const uint32_t native = first->gpuFailure().nativeStatus;
          info_.opening.refused = amf_detail::askBit(Ask::usage); info_.opening.first = native >= 100 ? native : askRecord(Ask::usage, int(native));
          facts_ |= amf_detail::factOtherUsage | (question.needed ? amf_detail::factNeededOnly : 0);
        }
        configure(question.usage); return;
      } catch (const Failure& error) {
        state_->closeEncoder();
        const auto& why = error.gpuFailure();
        if (amf_detail::endsEverything(int(why.nativeStatus % 100))) throw;
        const bool setting = why.site == uint32_t(Site::amfSetting), opening = why.site == uint32_t(Site::amfInitialize) || why.site == uint32_t(Site::amfHeld);
        if (!first) first = error;
        if (question.needed || !(opening || (setting && question.usage == AMF_VIDEO_ENCODER_USAGE_ULTRA_LOW_LATENCY))) throw *first;
      }
    }
  }
  void without(Ask ask, int result) {
    info_.opening.refused |= amf_detail::askBit(ask);
    if (!info_.opening.first) info_.opening.first = askRecord(ask, result);
  }
  // One setting: asked for, read back, and judged by what the stream needs it for.
  Verdict put(Ask ask, const wchar_t* name, const amf::AMFVariant& value, Need need, AMF_RESULT& result) {
    result = state_->encoder->SetProperty(name, static_cast<const amf::AMFVariantStruct&>(value));
    if (amf_detail::endsEverything(result)) throw failed(result, encoderGpuCapabilityUnsupported, "AMD H264 setting failed", Site::amfSetting, askRecord(ask, result));
    return amf_detail::verdict(need, result, holds(state_->encoder, ask, name, value));
  }
  void set(Ask ask, const wchar_t* name, const amf::AMFVariant& value, Need need) {
    if (neededOnly_ && need == Need::may) return;
    AMF_RESULT result = AMF_OK;
    const auto verdict = put(ask, name, value, need, result);
    if (verdict == Verdict::giveUp) throw Failure(encoderGpuCapabilityUnsupported, "AMD H264 setting was refused", failureDetail(Site::amfSetting, askRecord(ask, result)));
    if (verdict == Verdict::without) without(ask, result);
    else settings_.push_back({ask, name, value, need});
  }
  void set(Ask ask, const wchar_t* name, amf_int64 value, Need need) { set(ask, name, amf::AMFVariant(value), need); }
  void flag(Ask ask, const wchar_t* name, bool value, Need need) { set(ask, name, amf::AMFVariant(value), need); }
  // What the card says of itself. A figure it does not give is not known and refuses nothing: the encoder answers at Init.
  void abilities() {
    auto* encoder = state_->encoder.operator->();
    const auto lacks = [](Ask ask, const char* what) { return Failure(encoderGpuCapabilityUnsupported, what, failureDetail(Site::amfCapability, askRecord(ask, 0))); };
    amf::AMFCapsPtr caps; amf::AMFIOCapsPtr input;
    requireAmf(encoder->GetCaps(&caps), encoderGpuCapabilityUnsupported, "AMD H264 capabilities unavailable", Site::amfCapability, uint32_t(Ask::capabilities));
    if (!caps || (caps->GetAccelerationType() != amf::AMF_ACCEL_HARDWARE && caps->GetAccelerationType() != amf::AMF_ACCEL_GPU))
      throw lacks(Ask::hardware, "AMD H264 component is not hardware accelerated");
    if (caps->GetInputCaps(&input) == AMF_OK && input) {
      amf_int32 minWidth = 0, maxWidth = 0, minHeight = 0, maxHeight = 0;
      input->GetWidthRange(&minWidth, &maxWidth); input->GetHeightRange(&minHeight, &maxHeight);
      if (minWidth < 0 || minHeight < 0 || maxWidth < 1 || maxHeight < 1 ||
          !pictureFits({uint32_t(minWidth), uint32_t(minHeight), uint32_t(maxWidth), uint32_t(maxHeight), 0, 0}, uint32_t(width_), uint32_t(height_), uint32_t(fps_)))
        throw lacks(Ask::pictureSize, "Requested picture exceeds actual AMD H264 dimensions");
      bool nv12 = false, dx11 = false; amf_bool native = false;
      const auto formats = std::min(input->GetNumOfFormats(), 256), memories = std::min(input->GetNumOfMemoryTypes(), 256);
      for (amf_int32 i = 0; i < formats; ++i) { amf::AMF_SURFACE_FORMAT format = amf::AMF_SURFACE_UNKNOWN; if (input->GetFormatAt(i, &format, &native) == AMF_OK && format == amf::AMF_SURFACE_NV12) nv12 = true; }
      for (amf_int32 i = 0; i < memories; ++i) { amf::AMF_MEMORY_TYPE memory = amf::AMF_MEMORY_UNKNOWN; if (input->GetMemoryTypeAt(i, &memory, &native) == AMF_OK && memory == amf::AMF_MEMORY_DX11) dx11 = true; }
      if (!nv12) throw lacks(Ask::nv12, "AMD H264 takes no NV12 pictures");
      if (!dx11) throw lacks(Ask::dx11, "AMD H264 takes no D3D11 pictures");
    }
    if (const auto profile = read(caps, AMF_VIDEO_ENCODER_CAP_MAX_PROFILE); profile && *profile > 0 && *profile < AMF_VIDEO_ENCODER_PROFILE_BASELINE)
      throw lacks(Ask::baseline, "AMD H264 Baseline profile unavailable");
    const auto bitrate = read(caps, AMF_VIDEO_ENCODER_CAP_MAX_BITRATE);
    maximumBitrate_ = bitrate && *bitrate >= encoderMinimumBitrate ? std::min<amf_int64>(*bitrate, encoderMaximumBitrate) : encoderMaximumBitrate;
    const auto level = amf_detail::openingLevel(uint32_t(width_), uint32_t(height_), uint32_t(fps_), uint64_t(bitrate_), read(caps, AMF_VIDEO_ENCODER_CAP_MAX_LEVEL).value_or(0));
    if (!level) throw lacks(Ask::level, "No AMD H264 level holds the requested picture");
    level_ = *level;
  }
  void configure(amf_int64 usage) {
    requireAmf(state_->factory->CreateComponent(state_->context, AMFVideoEncoderVCE_AVC, &state_->encoder), encoderGpuCapabilityUnsupported, "AMD H264 hardware component unavailable", Site::amfComponent);
    if (!state_->encoder) throw Failure(encoderGpuCapabilityUnsupported, "AMD H264 component unavailable", failureDetail(Site::amfComponent));
    abilities();
    auto* encoder = state_->encoder.operator->();
    // The usage first: it sets every other default ("fully configures parameter set", VideoEncoderVCE.h). Whether it was
    // taken is all there is to know of it.
    if (const auto result = encoder->SetProperty(AMF_VIDEO_ENCODER_USAGE, usage); result != AMF_OK)
      throw failed(result, encoderGpuCapabilityUnsupported, "AMD H264 usage was refused", Site::amfSetting, askRecord(Ask::usage, result));
    set(Ask::frameSize, AMF_VIDEO_ENCODER_FRAMESIZE, amf::AMFVariant(AMFConstructSize(width_, height_)), Need::must);
    set(Ask::frameRate, AMF_VIDEO_ENCODER_FRAMERATE, amf::AMFVariant(AMFConstructRate(uint32_t(fps_), 1)), Need::must);
    set(Ask::qualityPreset, AMF_VIDEO_ENCODER_QUALITY_PRESET, AMF_VIDEO_ENCODER_QUALITY_PRESET_SPEED, Need::may);
    setBaseline();
    // B pictures and intra refresh before the references: the API has them only with more than one reference and no
    // long-term one (AMF Video Encode API, AMF_VIDEO_ENCODER_B_PIC_PATTERN), and one reference is asked for after them.
    set(Ask::bPictures, AMF_VIDEO_ENCODER_B_PIC_PATTERN, 0, Need::never);
    set(Ask::consecutiveBPictures, AMF_VIDEO_ENCODER_MAX_CONSECUTIVE_BPICTURES, 0, Need::may);
    set(Ask::intraRefresh, AMF_VIDEO_ENCODER_INTRA_REFRESH_NUM_MBS_PER_SLOT, 0, Need::may);
    set(Ask::temporalLayers, AMF_VIDEO_ENCODER_NUM_TEMPORAL_ENHANCMENT_LAYERS, 1, Need::may);
    set(Ask::longTermFrames, AMF_VIDEO_ENCODER_MAX_LTR_FRAMES, 0, Need::may);
    set(Ask::referenceFrames, AMF_VIDEO_ENCODER_MAX_NUM_REFRAMES, 1, Need::may);
    set(Ask::profileLevel, AMF_VIDEO_ENCODER_PROFILE_LEVEL, level_.value, Need::may);
    flag(Ask::lowLatency, AMF_VIDEO_ENCODER_LOWLATENCY_MODE, true, Need::may);
    flag(Ask::preAnalysis, AMF_VIDEO_ENCODER_PRE_ANALYSIS_ENABLE, false, Need::never);  // it looks at pictures to come
    set(Ask::preEncode, AMF_VIDEO_ENCODER_PREENCODE_ENABLE, AMF_VIDEO_ENCODER_PREENCODE_DISABLED, Need::may);
    if (encoder->HasProperty(AMF_VIDEO_ENCODER_ENABLE_SMART_ACCESS_VIDEO)) flag(Ask::smartAccess, AMF_VIDEO_ENCODER_ENABLE_SMART_ACCESS_VIDEO, false, Need::may);
    set(Ask::rateControl, AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD, AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_CBR, Need::must);
    flag(Ask::skipFrames, AMF_VIDEO_ENCODER_RATE_CONTROL_SKIP_FRAME_ENABLE, false, Need::never);  // every picture has its output
    flag(Ask::fillerData, AMF_VIDEO_ENCODER_FILLER_DATA_ENABLE, false, Need::may);
    flag(Ask::adaptiveQuantization, AMF_VIDEO_ENCODER_ENABLE_VBAQ, false, Need::may);
    flag(Ask::enforceHrd, AMF_VIDEO_ENCODER_ENFORCE_HRD, true, Need::may);
    set(Ask::entropyCoding, AMF_VIDEO_ENCODER_CABAC_ENABLE, AMF_VIDEO_ENCODER_CALV, Need::may);
    // The API's automatic IDR spacing range is0..1000. Keep the common60s GOP
    // without inventing a resolution/fps ceiling: submit each scheduled IDR.
    // And a picture's type can be forced only with 0 (AMF_VIDEO_ENCODER_FORCE_PICTURE_TYPE): the IDR that answers a loss.
    set(Ask::idrPeriod, AMF_VIDEO_ENCODER_IDR_PERIOD, 0, Need::must);
    set(Ask::headerSpacing, AMF_VIDEO_ENCODER_HEADER_INSERTION_SPACING, 0, Need::may);
    set(Ask::outputMode, AMF_VIDEO_ENCODER_OUTPUT_MODE, AMF_VIDEO_ENCODER_OUTPUT_MODE_FRAME, Need::may);
    set(Ask::queryTimeout, AMF_VIDEO_ENCODER_QUERY_TIMEOUT, 0, Need::may); // QueryOutput must not block; own polling deadline in collect().
    colours();
    told_ = amf_int64(bounded(uint64_t(bitrate_))); bitrate_ = int(told_);
    set(Ask::peakBitrate, AMF_VIDEO_ENCODER_PEAK_BITRATE, told_, Need::may);  // CBR holds the target; the peak is for the other methods
    set(Ask::targetBitrate, AMF_VIDEO_ENCODER_TARGET_BITRATE, told_, Need::must);
    set(Ask::vbvBuffer, AMF_VIDEO_ENCODER_VBV_BUFFER_SIZE, share(told_), Need::may);
    set(Ask::maximumPicture, AMF_VIDEO_ENCODER_MAX_AU_SIZE, largest(told_), Need::may);
    initialize();
  }
  void setBaseline() {
    AMF_RESULT first = AMF_OK, second = AMF_OK;
    for (const auto profile : {AMF_VIDEO_ENCODER_PROFILE_BASELINE, AMF_VIDEO_ENCODER_PROFILE_CONSTRAINED_BASELINE}) {
      const amf::AMFVariant value{amf_int64(profile)};
      if (put(Ask::profile, AMF_VIDEO_ENCODER_PROFILE, value, Need::must, profile == AMF_VIDEO_ENCODER_PROFILE_BASELINE ? first : second) == Verdict::taken) {
        settings_.push_back({Ask::profile, AMF_VIDEO_ENCODER_PROFILE, value, Need::must}); return;
      }
    }
    throw Failure(encoderGpuCapabilityUnsupported, "AMD H264 Baseline profile was refused", failureDetail(Site::amfSetting, askRecord(Ask::profile, first)));
  }
  // The pictures are BT.601 limited. In and out are told alike so that nothing is converted in between; where only one of
  // a pair was taken, both go back to what they are when nothing is said. What the stream then says is read in checkStream().
  void colours() {
    const auto pair = [&](Ask in, const wchar_t* inName, Ask out, const wchar_t* outName, amf_int64 value, amf_int64 nothing) {
      set(in, inName, value, Need::may); set(out, outName, value, Need::may);
      const bool inTaken = !(info_.opening.refused & amf_detail::askBit(in)), outTaken = !(info_.opening.refused & amf_detail::askBit(out));
      if (inTaken == outTaken) return;
      (void)state_->encoder->SetProperty(inTaken ? inName : outName, nothing);
      std::erase_if(settings_, [&](const Setting& setting) { return setting.ask == in || setting.ask == out; });
    };
    pair(Ask::inputProfile, AMF_VIDEO_ENCODER_INPUT_COLOR_PROFILE, Ask::outputProfile, AMF_VIDEO_ENCODER_OUTPUT_COLOR_PROFILE, AMF_VIDEO_CONVERTER_COLOR_PROFILE_601, AMF_VIDEO_CONVERTER_COLOR_PROFILE_UNKNOWN);
    pair(Ask::inputPrimaries, AMF_VIDEO_ENCODER_INPUT_COLOR_PRIMARIES, Ask::outputPrimaries, AMF_VIDEO_ENCODER_OUTPUT_COLOR_PRIMARIES, AMF_COLOR_PRIMARIES_UNSPECIFIED, AMF_COLOR_PRIMARIES_UNDEFINED);
    pair(Ask::inputTransfer, AMF_VIDEO_ENCODER_INPUT_TRANSFER_CHARACTERISTIC, Ask::outputTransfer, AMF_VIDEO_ENCODER_OUTPUT_TRANSFER_CHARACTERISTIC, AMF_COLOR_TRANSFER_CHARACTERISTIC_UNSPECIFIED, AMF_COLOR_TRANSFER_CHARACTERISTIC_UNDEFINED);
    flag(Ask::fullRange, AMF_VIDEO_ENCODER_FULL_RANGE_COLOR, false, Need::may);
  }
  void initialize() {
    auto* encoder = state_->encoder.operator->();
    // The figure follows the preset and the other settings, and some drivers give none (0, or no such property: AMF issues
    // 342 and 513): then it is not known. It refuses nothing (encoder-rate-v1, gpu_h264_nvenc.cpp): the card answers for
    // itself. One that does not open above it is told as an unsupported rate.
    amf::AMFCapsPtr caps; info_.statedMacroblockRate = 0;
    if (encoder->GetCaps(&caps) == AMF_OK && caps) if (const auto stated = read(caps, AMF_VIDEO_ENCODER_CAP_MAX_THROUGHPUT); stated && *stated > 0) { info_.statedMacroblockRate = uint64_t(*stated); facts_ |= amf_detail::factRateStated; }
    requireAmf(encoder->Init(amf::AMF_SURFACE_NV12, width_, height_),
      aboveStatedRate(info_.statedMacroblockRate, uint32_t(width_), uint32_t(height_), uint32_t(fps_)) ? encoderGpuCapabilityUnsupported : encoderGpuInitializationFailed,
      "Selected AMD H264 encoder initialization failed", Site::amfInitialize);
    // Init may settle on other values than those it was given: what the encoder holds now is what counts.
    for (const auto& setting : settings_) {
      if (holds(encoder, setting.ask, setting.name, setting.value) != Holds::other) continue;
      if (setting.need == Need::may) { without(setting.ask, 0); continue; }
      throw Failure(setting.ask == Ask::frameRate ? encoderGpuCapabilityUnsupported : encoderGpuInitializationFailed, "AMD H264 encoder settled on another value", failureDetail(Site::amfHeld, askRecord(setting.ask, 0)));
    }
    settings_.clear();
    if (const auto level = amf_detail::levelOf(read(encoder, AMF_VIDEO_ENCODER_PROFILE_LEVEL).value_or(0))) level_ = *level;
    asksForMore_ = read(encoder, AMF_VIDEO_ENCODER_QUERY_TIMEOUT) == 0;  // otherwise one more question could wait for its time
    if (runtimeWrite(AMF_VIDEO_ENCODER_TARGET_BITRATE)) facts_ |= amf_detail::factLiveRate;
    if (runtimeWrite(AMF_VIDEO_ENCODER_VBV_BUFFER_SIZE)) facts_ |= amf_detail::factLiveBuffer;
    readHeaders();
  }
  // SPS and PPS as the encoder has them, for an IDR that comes without.
  void readHeaders() {
    headers_.clear();
    amf::AMFVariant value;
    if (state_->encoder->GetProperty(AMF_VIDEO_ENCODER_EXTRADATA, static_cast<amf::AMFVariantStruct*>(&value)) != AMF_OK || value.type != amf::AMF_VARIANT_INTERFACE || !value.pInterface) return;
    amf::AMFBufferPtr buffer(value.pInterface);
    if (!buffer || !buffer->GetNative() || !buffer->GetSize() || buffer->GetSize() > 4096) return;
    const auto* bytes = static_cast<const uint8_t*>(buffer->GetNative());
    headers_.assign(bytes, bytes + buffer->GetSize());
  }
  bool runtimeWrite(const wchar_t* property) const {
    const amf::AMFPropertyInfo* info = nullptr;
    return state_->encoder->GetPropertyInfo(property, &info) == AMF_OK && info && (info->accessType & amf::AMF_PROPERTY_ACCESS_WRITE_RUNTIME) != 0;
  }
  void checkDevice() const {
    if (const HRESULT reason = state_->device->GetDeviceRemovedReason(); FAILED(reason)) throw Failure(encoderGpuDeviceLost, "Selected AMD D3D11 device was lost", failureDetail(Site::amfDevice, uint32_t(reason)));
  }
  uint64_t bounded(uint64_t target) const { return amf_detail::levelBoundedRate(target, level_, uint64_t(maximumBitrate_)); }
  static constexpr amf_int64 mostBits = amf_int64(encoderMaximumFrameBytes) * 8;
  static_assert(mostBits <= 100000000, "AMF Video Encode API: MAX_AU_SIZE is 0 to 100 000 000 bits, and 0 is no limit");
  // The buffer: one picture's share of the target, which is what the Host gives NVENC (nvencRate: a one-frame buffer, so
  // that no picture waits for the one before it).
  amf_int64 share(amf_int64 told) const { return std::max<amf_int64>(1000, std::min<amf_int64>(told / fps_, mostBits)); }
  // And the largest picture, an IDR too, which is this card's answer to every lost picture. The buffer alone does not hold
  // one: scene changes came at five to eight times the average, and AMD's answer is AMF_VIDEO_ENCODER_MAX_AU_SIZE (AMF issue
  // 577), which its rate control may still exceed for the picture's quality. Four shares: one cannot hold an IDR of a large
  // picture at a low target.
  amf_int64 largest(amf_int64 told) const { return amf_int64(amf_detail::largestPicture(uint64_t(share(told)), uint32_t(width_), uint32_t(height_), uint64_t(mostBits))); }
  // Whether the encoder holds the whole target for this pace.
  bool wholeShare() const { return uint64_t(told_) >= amf_detail::toldRate(uint64_t(bitrate_), uint32_t(fps_), uint32_t(paced_)); }
  // Live: "changes will be flushed to encoder only before the next Submit()" (AMF Video Encode API 2.2.2). The target has to
  // be taken. The peak means nothing to CBR, and with the buffer or the largest picture of before the stream is right but
  // less even.
  void changeRate(int bitrate, int paced) {
    const auto told = amf_int64(bounded(amf_detail::toldRate(uint64_t(bitrate), uint32_t(fps_), uint32_t(paced))));
    if (told == told_) return;
    auto* encoder = state_->encoder.operator->();
    if (told > told_ && !neededOnly_) (void)encoder->SetProperty(AMF_VIDEO_ENCODER_PEAK_BITRATE, told);
    AMF_RESULT result = AMF_OK;
    if (put(Ask::targetBitrate, AMF_VIDEO_ENCODER_TARGET_BITRATE, amf::AMFVariant(told), Need::must, result) != Verdict::taken)
      throw Failure(encoderGpuReconfigureFailed, "AMD H264 bitrate change was refused", failureDetail(Site::amfReconfigure, askRecord(Ask::targetBitrate, result)));
    if (told < told_ && !neededOnly_) (void)encoder->SetProperty(AMF_VIDEO_ENCODER_PEAK_BITRATE, told);
    if (!neededOnly_) { (void)encoder->SetProperty(AMF_VIDEO_ENCODER_VBV_BUFFER_SIZE, share(told)); (void)encoder->SetProperty(AMF_VIDEO_ENCODER_MAX_AU_SIZE, largest(told)); }
    told_ = told;
  }
  static std::optional<amf_detail::PlaneLayout> plane(amf::AMFPlane* value, uint32_t pixels, uint32_t rows, uint32_t pixelBytes) {
    if (!value || !value->GetNative() || value->IsTiled()) return {};
    const auto layout = amf_detail::planeLayout(pixels, rows, pixelBytes, value->GetWidth(), value->GetHeight(), value->GetPixelSizeInBytes(), value->GetOffsetX(), value->GetOffsetY(), value->GetHPitch(), value->GetVPitch());
    if (!layout || reinterpret_cast<uintptr_t>(value->GetNative()) > UINTPTR_MAX - layout->bytes) return {};
    return layout;
  }
  static void copyPlane(amf::AMFPlane* target, const amf_detail::PlaneLayout& layout, const uint8_t* source, size_t rowBytes) {
    auto* destination = static_cast<uint8_t*>(target->GetNative());
    for (size_t row = 0; row < layout.rows; ++row) std::memcpy(destination + row * layout.pitch, source + row * rowBytes, rowBytes);
  }
  struct Setting { Ask ask; const wchar_t* name; amf::AMFVariant value; Need need; };
  std::unique_ptr<State> state_;
  int width_, height_, fps_, bitrate_;
  // The rate pictures come at now (setFrameRate), and the target the encoder holds for it (toldRate).
  int paced_;
  amf_int64 told_ = 0, maximumBitrate_ = encoderMaximumBitrate;
  amf_detail::Level level_{};
  std::vector<Setting> settings_;  // those taken, until Init has answered for them
  std::vector<uint8_t> headers_;
  uint32_t facts_ = 0;
  uint64_t frameCount_ = 0, lastPts_ = 0;
  bool havePts_ = false, keyRequested_ = false, forcedIdr_ = false, textureInput_ = false, asksForMore_ = false, neededOnly_ = false;
  EncoderHardwareInfo info_;
};
std::unique_ptr<EncoderImplementation> ask(int width, int height, int fps, int bitrate, const Adapter& adapter, ID3D11Device* shared) {
  // The capture's device first; an AMF runtime that refuses it opens on its own device. What the card says of itself and
  // of a setting does not depend on the device: not asked twice.
  if (shared) try { return std::make_unique<AmfEncoder>(width, height, fps, bitrate, adapter, shared); }
  catch (const Failure& error) { const auto site = error.gpuFailure().site; if (site == uint32_t(Site::amfCapability) || site == uint32_t(Site::amfSetting)) throw; }
  catch (...) {}
  return std::make_unique<AmfEncoder>(width, height, fps, bitrate, adapter, nullptr);
}
// An answer of the card or its driver about itself, which another question would only bring again. Not one: a card that is
// gone or out of memory, a runtime that is not there (nothing was asked of it), and a picture that is too large.
bool lasts(const Failure& error) {
  if (error.code() == encoderGpuDeviceLost || error.code() == encoderGpuAllocationFailed) return false;
  const auto& why = error.gpuFailure(); const auto about = Ask(why.nativeStatus / 100);
  if (why.site == uint32_t(Site::amfCapability)) return about != Ask::pictureSize && about != Ask::level;
  return why.site == uint32_t(Site::amfContext) || why.site == uint32_t(Site::amfComponent) || why.site == uint32_t(Site::amfSetting) ||
    why.site == uint32_t(Site::amfInitialize) || why.site == uint32_t(Site::amfHeld);
}
}
std::unique_ptr<EncoderImplementation> createAmfEncoder(int width, int height, int fps, int bitrate, const Adapter& adapter, ID3D11Device* shared, bool alone) {
  // Asked nothing: with a card of another vendor beside it (not `alone`), that one's rate is found as if this one were not
  // there (StreamRefreshProbe, and the Encoder's next lower rate in media.cpp).
  if (fps > (alone ? amf_detail::askedRate(uint64_t(std::max(width, 0)), uint64_t(std::max(height, 0))) : 60))
    throw Failure(encoderGpuCapabilityUnsupported, "An AMD card is not asked for this many pictures a second", failureDetail(Site::amfCapability, amfRateNotAsked));
  // A card that is known not to open costs three questions on each of two devices, and nothing more after that: the later
  // stream is told the same reason, and writes it (CardMemory).
  std::optional<amf_detail::CardMemory::Why> known;
  { std::lock_guard lock(learnedMutex); known = learned.held(adapter.luid, uint32_t(width), uint32_t(height)); if (!learned.textures(adapter.luid)) shared = nullptr; }
  if (known) { auto why = failureDetail(known->site, known->native); why.lasting = why.remembered = true; throw Failure(known->code, "The AMD H264 encoder did not open earlier in this process", why); }
  try { return ask(width, height, fps, bitrate, adapter, shared); }
  catch (const Failure& error) {
    const auto& why = error.gpuFailure();
    if (!lasts(error)) throw;
    // amf-rate-v1: whatever the driver says against an encoder above 60 a second, it may be the rate. The next lower one is
    // asked (media.cpp), and nothing is learned of the card before 60: that rate it took until now.
    if (fps > 60) throw Failure(encoderGpuCapabilityUnsupported, "The AMD H264 encoder did not open at this rate", why);
    // Init refused above the rate the card states (initialize): said of pictures as large as this one, not of the card.
    const bool rate = error.code() == encoderGpuCapabilityUnsupported && why.site == uint32_t(Site::amfInitialize);
    std::lock_guard lock(learnedMutex); learned.failed(adapter.luid, uint32_t(width), uint32_t(height), {error.code(), why.site, why.nativeStatus}, rate);
    throw;
  }
}
}
