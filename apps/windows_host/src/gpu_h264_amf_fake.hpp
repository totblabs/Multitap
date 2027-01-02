#pragma once
// A fake AMF runtime for gpu_h264_amf_test.cpp: the interfaces of AMD's public headers, answered from a script instead of
// by a driver. The H.264 it gives is real (x264), so that the client's decoder can say what a person would have seen. It
// shows what the Host does with each answer. It says nothing about what an AMD driver answers: no card was there.
#include "media.hpp"
#include "gpu_h264_policy.hpp"
#include "gpu_h264_amf_policy.hpp"
#include <core/Factory.h>
#include <components/VideoEncoderVCE.h>
#include <d3d11.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace host { std::unique_ptr<EncoderImplementation> createX264Encoder(int, int, int, int, const X264Settings&); }
namespace fakeamf {
using Name = std::wstring;
enum class Output {
  good, none, garbage, predicted, bPicture, otherSize, otherProfile, noHeaders, wrongTime, twice, late, lost, empty,
};
struct Script {
  // SetProperty before Init and after it, by name.
  std::map<Name, AMF_RESULT> refuse, refuseLive;
  std::map<std::pair<Name, amf_int64>, AMF_RESULT> refuseValue;  // only this value of it
  amf_int64 usageOnly = -1;  // refusals hold for this usage only
  // What GetProperty says instead: a value the property keeps whatever it is given, or that it cannot be read.
  std::map<Name, amf::AMFVariant> keeps, settles;  // settles: from Init on
  std::set<Name> hidden;
  // A number kept as a flag, or a flag as a number.
  std::set<Name> otherType;
  // The card. An absent figure is not given at all.
  std::map<Name, amf_int64> figures{{AMF_VIDEO_ENCODER_CAP_MAX_BITRATE, 1000000000}, {AMF_VIDEO_ENCODER_CAP_MAX_PROFILE, 100}, {AMF_VIDEO_ENCODER_CAP_MAX_LEVEL, 52}, {AMF_VIDEO_ENCODER_CAP_MAX_THROUGHPUT, 3000000}};
  bool inputCaps = true;
  amf_int32 maximumWidth = 4096, maximumHeight = 4096;
  amf::AMF_ACCELERATION_TYPE acceleration = amf::AMF_ACCEL_HARDWARE;
  AMF_RESULT context = AMF_OK, device = AMF_OK, component = AMF_OK;
  std::map<amf_int64, AMF_RESULT> initialize;  // by usage
  int initializeAbove = 0;                     // a frame rate above this does not open
  Name initializeWithout;                      // Init fails where this was set
  std::map<Name, AMF_RESULT> refusePicture;    // on a picture
  AMF_RESULT wrap = AMF_OK, submitTexture = AMF_OK, submit = AMF_OK, query = AMF_OK, allocate = AMF_OK;
  Output output = Output::good; int from = 0;  // from this picture on
  bool texturesSilent = false;  // what was given as a texture never comes out
  int initializeWider = 0;      // a picture wider than this does not open
  int codingMs = 0;
  bool typeUnsaid = false, headersGiven = true;
  std::vector<std::pair<std::string, std::string>> stream;  // x264 parameters (the colours the SPS says)
};
// What was asked of the runtime, for the test to read.
struct Log {
  std::vector<Name> asked;          // settings in their order, before Init
  std::map<Name, amf_int64> held;   // what the last encoder held when it was let go or asked
  AMFRate pace{};                   // and how many pictures a second it was told
  int opened = 0, live = 0, pictures = 0, textures = 0, keys = 0, submitted = 0;
  int early = 0;  // textures the Host let go while the encoder still had their picture
};
inline Script script;
inline Log seen;
// Put on a texture, it goes with it.
class Marker final : public IUnknown {
 public:
  explicit Marker(std::shared_ptr<bool> there) : there_(std::move(there)) { ++live; }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** result) override { if (id != __uuidof(IUnknown)) { *result = nullptr; return E_NOINTERFACE; } AddRef(); *result = this; return S_OK; }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
  ULONG STDMETHODCALLTYPE Release() override { const auto left = --references_; if (!left) delete this; return left; }
  static inline std::atomic<int> live{0};
 private:
  ~Marker() { *there_ = false; --live; }
  std::shared_ptr<bool> there_; std::atomic<ULONG> references_{0};
};

template<class Interface> class Object : public Interface {
 public:
  virtual ~Object() { --objects; }
  Object() { ++objects; }
  amf_long AMF_STD_CALL Acquire() override { return ++references_; }
  amf_long AMF_STD_CALL Release() override { const auto left = --references_; if (!left) delete this; return left; }
  static inline std::atomic<int> objects{0};
 private:
  std::atomic<amf_long> references_{0};
};
template<class Base, class... Interfaces> AMF_RESULT query(Base* self, const amf::AMFGuid& id, void** result) {
  const auto same = [&](const amf::AMFGuid& other) { return !std::memcmp(&id, &other, sizeof(id)); };
  void* found = nullptr;
  (void)((same(Interfaces::IID()) ? (found = static_cast<Interfaces*>(self), true) : false) || ...);
  if (!found) return AMF_NO_INTERFACE;
  self->Acquire(); *result = found; return AMF_OK;
}
// AMD's property storage without observers or enumeration: nothing of the Host uses them.
template<class Interface> class Stored : public Object<Interface> {
 public:
  using amf::AMFPropertyStorage::GetProperty; using amf::AMFPropertyStorage::SetProperty;
  AMF_RESULT AMF_STD_CALL SetProperty(const wchar_t* name, amf::AMFVariantStruct value) override { values_[name] = amf::AMFVariant(value); return AMF_OK; }
  AMF_RESULT AMF_STD_CALL GetProperty(const wchar_t* name, amf::AMFVariantStruct* value) const override {
    const auto at = values_.find(name); if (at == values_.end()) return AMF_NOT_FOUND;
    return amf::AMFVariantCopy(value, const_cast<amf::AMFVariant*>(&at->second));
  }
  amf_bool AMF_STD_CALL HasProperty(const wchar_t* name) const override { return values_.contains(name); }
  amf_size AMF_STD_CALL GetPropertyCount() const override { return values_.size(); }
  AMF_RESULT AMF_STD_CALL GetPropertyAt(amf_size, wchar_t*, amf_size, amf::AMFVariantStruct*) const override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL Clear() override { values_.clear(); return AMF_OK; }
  AMF_RESULT AMF_STD_CALL AddTo(amf::AMFPropertyStorage*, amf_bool, amf_bool) const override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL CopyTo(amf::AMFPropertyStorage*, amf_bool) const override { return AMF_NOT_IMPLEMENTED; }
  void AMF_STD_CALL AddObserver(amf::AMFPropertyStorageObserver*) override {}
  void AMF_STD_CALL RemoveObserver(amf::AMFPropertyStorageObserver*) override {}
 protected:
  amf_int64 whole(const wchar_t* name, amf_int64 otherwise) const {
    const auto at = values_.find(name); if (at == values_.end()) return otherwise;
    return at->second.type == amf::AMF_VARIANT_BOOL ? amf_int64(at->second.boolValue) : at->second.type == amf::AMF_VARIANT_INT64 ? at->second.int64Value : otherwise;
  }
  std::map<Name, amf::AMFVariant> values_;
};
template<class Interface, amf::AMF_DATA_TYPE Kind> class Data : public Stored<Interface> {
 public:
  amf::AMF_MEMORY_TYPE AMF_STD_CALL GetMemoryType() override { return memory_; }
  AMF_RESULT AMF_STD_CALL Duplicate(amf::AMF_MEMORY_TYPE, amf::AMFData**) override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL Convert(amf::AMF_MEMORY_TYPE type) override { memory_ = type; return AMF_OK; }
  AMF_RESULT AMF_STD_CALL Interop(amf::AMF_MEMORY_TYPE) override { return AMF_NOT_IMPLEMENTED; }
  amf::AMF_DATA_TYPE AMF_STD_CALL GetDataType() override { return Kind; }
  amf_bool AMF_STD_CALL IsReusable() override { return false; }
  void AMF_STD_CALL SetPts(amf_pts pts) override { pts_ = pts; }
  amf_pts AMF_STD_CALL GetPts() override { return pts_; }
  void AMF_STD_CALL SetDuration(amf_pts duration) override { duration_ = duration; }
  amf_pts AMF_STD_CALL GetDuration() override { return duration_; }
 protected:
  amf::AMF_MEMORY_TYPE memory_ = amf::AMF_MEMORY_HOST; amf_pts pts_ = 0, duration_ = 0;
};
class Buffer final : public Data<amf::AMFBuffer, amf::AMF_DATA_BUFFER> {
 public:
  explicit Buffer(std::vector<uint8_t> bytes) : bytes_(std::move(bytes)) {}
  AMF_RESULT AMF_STD_CALL QueryInterface(const amf::AMFGuid& id, void** result) override { return query<Buffer, amf::AMFBuffer, amf::AMFData, amf::AMFPropertyStorage, amf::AMFInterface>(this, id, result); }
  AMF_RESULT AMF_STD_CALL SetSize(amf_size size) override { bytes_.resize(size); return AMF_OK; }
  amf_size AMF_STD_CALL GetSize() override { return bytes_.size(); }
  void* AMF_STD_CALL GetNative() override { return bytes_.data(); }
  using Stored<amf::AMFBuffer>::AddObserver; using Stored<amf::AMFBuffer>::RemoveObserver;
  void AMF_STD_CALL AddObserver(amf::AMFBufferObserver*) override {}
  void AMF_STD_CALL RemoveObserver(amf::AMFBufferObserver*) override {}
 private:
  std::vector<uint8_t> bytes_;
};
// Planes live inside their surface and are never released on their own.
class Plane final : public amf::AMFPlane {
 public:
  Plane(amf::AMF_PLANE_TYPE type, std::vector<uint8_t>& bytes, int width, int height, int pixel, int pitch) : type_(type), bytes_(bytes), width_(width), height_(height), pixel_(pixel), pitch_(pitch) {}
  amf_long AMF_STD_CALL Acquire() override { return 1; }
  amf_long AMF_STD_CALL Release() override { return 1; }
  AMF_RESULT AMF_STD_CALL QueryInterface(const amf::AMFGuid&, void**) override { return AMF_NO_INTERFACE; }
  amf::AMF_PLANE_TYPE AMF_STD_CALL GetType() override { return type_; }
  void* AMF_STD_CALL GetNative() override { return bytes_.data(); }
  amf_int32 AMF_STD_CALL GetPixelSizeInBytes() override { return pixel_; }
  amf_int32 AMF_STD_CALL GetOffsetX() override { return 0; }
  amf_int32 AMF_STD_CALL GetOffsetY() override { return 0; }
  amf_int32 AMF_STD_CALL GetWidth() override { return width_; }
  amf_int32 AMF_STD_CALL GetHeight() override { return height_; }
  amf_int32 AMF_STD_CALL GetHPitch() override { return pitch_; }
  amf_int32 AMF_STD_CALL GetVPitch() override { return height_; }
  bool AMF_STD_CALL IsTiled() override { return false; }
 private:
  amf::AMF_PLANE_TYPE type_; std::vector<uint8_t>& bytes_; int width_, height_, pixel_, pitch_;
};
class Surface final : public Data<amf::AMFSurface, amf::AMF_DATA_SURFACE> {
 public:
  // The pitch is wider than the picture, as a driver's is.
  Surface(int width, int height) : width_(width), height_(height), pitch_((width + 255) / 256 * 256), luma_(size_t(pitch_) * height), chroma_(size_t(pitch_) * height / 2),
    y_(amf::AMF_PLANE_Y, luma_, width, height, 1, pitch_), uv_(amf::AMF_PLANE_UV, chroma_, width / 2, height / 2, 2, pitch_) {}
  // No reference is taken: AMD's documentation does not say that AMF takes one.
  Surface(ID3D11Texture2D* texture, int width, int height) : Surface(width, height) {
    static const GUID mark{0x6f0d5a31, 0x8a27, 0x4c57, {0x9b, 0x1e, 0x35, 0x70, 0xd2, 0x11, 0x6a, 0x0c}};
    texture_ = texture; memory_ = amf::AMF_MEMORY_DX11; Com<Marker> marker(new Marker(there_));
    if (FAILED(texture->SetPrivateDataInterface(mark, marker.Get()))) throw std::runtime_error("fake texture mark");
  }
  AMF_RESULT AMF_STD_CALL QueryInterface(const amf::AMFGuid& id, void** result) override { return query<Surface, amf::AMFSurface, amf::AMFData, amf::AMFPropertyStorage, amf::AMFInterface>(this, id, result); }
  using Stored<amf::AMFSurface>::SetProperty;
  AMF_RESULT AMF_STD_CALL SetProperty(const wchar_t* name, amf::AMFVariantStruct value) override {
    if (const auto at = script.refusePicture.find(name); at != script.refusePicture.end()) return at->second;
    return Stored<amf::AMFSurface>::SetProperty(name, value);
  }
  amf::AMF_SURFACE_FORMAT AMF_STD_CALL GetFormat() override { return amf::AMF_SURFACE_NV12; }
  amf_size AMF_STD_CALL GetPlanesCount() override { return 2; }
  amf::AMFPlane* AMF_STD_CALL GetPlaneAt(amf_size index) override { return index ? &uv_ : &y_; }
  amf::AMFPlane* AMF_STD_CALL GetPlane(amf::AMF_PLANE_TYPE type) override { return type == amf::AMF_PLANE_Y ? &y_ : type == amf::AMF_PLANE_UV ? &uv_ : nullptr; }
  amf::AMF_FRAME_TYPE AMF_STD_CALL GetFrameType() override { return frame_; }
  void AMF_STD_CALL SetFrameType(amf::AMF_FRAME_TYPE type) override { frame_ = type; }
  AMF_RESULT AMF_STD_CALL SetCrop(amf_int32, amf_int32, amf_int32, amf_int32) override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL CopySurfaceRegion(amf::AMFSurface*, amf_int32, amf_int32, amf_int32, amf_int32, amf_int32, amf_int32) override { return AMF_NOT_IMPLEMENTED; }
  using Stored<amf::AMFSurface>::AddObserver; using Stored<amf::AMFSurface>::RemoveObserver;
  void AMF_STD_CALL AddObserver(amf::AMFSurfaceObserver*) override {}
  void AMF_STD_CALL RemoveObserver(amf::AMFSurfaceObserver*) override {}
  bool texture() const { return texture_ != nullptr; }
  // Whether somebody still holds the texture. D3D11 may put the end of one off: then it is there and has no reference.
  bool held() const { if (!texture_) return true; if (!*there_) return false; if (texture_->AddRef() < 2) return false; texture_->Release(); return true; }
  amf_int64 asked(const wchar_t* name) const { return whole(name, 0); }
  // The picture as the encoder reads it: from the texture itself where there is one.
  std::vector<uint8_t> nv12() const {
    std::vector<uint8_t> out(size_t(width_) * height_ * 3 / 2);
    if (!texture_) {
      for (int y = 0; y < height_; ++y) std::copy_n(luma_.data() + size_t(y) * pitch_, width_, out.data() + size_t(y) * width_);
      for (int y = 0; y < height_ / 2; ++y) std::copy_n(chroma_.data() + size_t(y) * pitch_, width_, out.data() + size_t(height_ + y) * width_);
      return out;
    }
    Com<ID3D11Device> device; Com<ID3D11DeviceContext> context; texture_->GetDevice(&device); device->GetImmediateContext(&context);
    D3D11_TEXTURE2D_DESC description{}; texture_->GetDesc(&description); description.Usage = D3D11_USAGE_STAGING; description.BindFlags = 0; description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Com<ID3D11Texture2D> copy; D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(device->CreateTexture2D(&description, nullptr, &copy))) throw std::runtime_error("fake staging texture");
    context->CopyResource(copy.Get(), texture_);
    if (FAILED(context->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &mapped))) throw std::runtime_error("fake staging map");
    for (int y = 0; y < height_ * 3 / 2; ++y) std::copy_n(static_cast<const uint8_t*>(mapped.pData) + size_t(y) * mapped.RowPitch, width_, out.data() + size_t(y) * width_);
    context->Unmap(copy.Get(), 0); return out;
  }
 private:
  template<class T> using Com = Microsoft::WRL::ComPtr<T>;
  int width_, height_, pitch_; std::vector<uint8_t> luma_, chroma_; Plane y_, uv_; ID3D11Texture2D* texture_ = nullptr; std::shared_ptr<bool> there_ = std::make_shared<bool>(true); amf::AMF_FRAME_TYPE frame_ = amf::AMF_FRAME_UNKNOWN;
};
class Input final : public Object<amf::AMFIOCaps> {
 public:
  AMF_RESULT AMF_STD_CALL QueryInterface(const amf::AMFGuid&, void**) override { return AMF_NO_INTERFACE; }
  void AMF_STD_CALL GetWidthRange(amf_int32* low, amf_int32* high) const override { *low = 128; *high = script.maximumWidth; }
  void AMF_STD_CALL GetHeightRange(amf_int32* low, amf_int32* high) const override { *low = 128; *high = script.maximumHeight; }
  amf_int32 AMF_STD_CALL GetVertAlign() const override { return 32; }
  amf_int32 AMF_STD_CALL GetNumOfFormats() const override { return 2; }
  AMF_RESULT AMF_STD_CALL GetFormatAt(amf_int32 index, amf::AMF_SURFACE_FORMAT* format, amf_bool* native) const override { *format = index ? amf::AMF_SURFACE_BGRA : amf::AMF_SURFACE_NV12; *native = !index; return AMF_OK; }
  amf_int32 AMF_STD_CALL GetNumOfMemoryTypes() const override { return 2; }
  AMF_RESULT AMF_STD_CALL GetMemoryTypeAt(amf_int32 index, amf::AMF_MEMORY_TYPE* memory, amf_bool* native) const override { *memory = index ? amf::AMF_MEMORY_HOST : amf::AMF_MEMORY_DX11; *native = !index; return AMF_OK; }
  amf_bool AMF_STD_CALL IsInterlacedSupported() const override { return false; }
};
class Caps final : public Stored<amf::AMFCaps> {
 public:
  Caps() { for (const auto& [name, value] : script.figures) values_[name] = amf::AMFVariant(value); }
  AMF_RESULT AMF_STD_CALL QueryInterface(const amf::AMFGuid&, void**) override { return AMF_NO_INTERFACE; }
  amf::AMF_ACCELERATION_TYPE AMF_STD_CALL GetAccelerationType() const override { return script.acceleration; }
  AMF_RESULT AMF_STD_CALL GetInputCaps(amf::AMFIOCaps** input) override { if (!script.inputCaps) return AMF_NOT_SUPPORTED; *input = new Input; (*input)->Acquire(); return AMF_OK; }
  AMF_RESULT AMF_STD_CALL GetOutputCaps(amf::AMFIOCaps**) override { return AMF_NOT_SUPPORTED; }
};
class Component final : public Stored<amf::AMFComponent> {
 public:
  using Clock = std::chrono::steady_clock;
  // The defaults of a driver, none of them what the Host wants, so that a refused setting stands at another value.
  Component() {
    ++seen.opened; ++seen.live; seen.asked.clear();
    const auto number = [&](const wchar_t* name, amf_int64 value) { values_[name] = amf::AMFVariant(value); };
    const auto flag = [&](const wchar_t* name, bool value) { values_[name] = amf::AMFVariant(value); };
    number(AMF_VIDEO_ENCODER_USAGE, 0); number(AMF_VIDEO_ENCODER_PROFILE, 77); number(AMF_VIDEO_ENCODER_PROFILE_LEVEL, 10); number(AMF_VIDEO_ENCODER_MAX_NUM_REFRAMES, 4); number(AMF_VIDEO_ENCODER_MAX_LTR_FRAMES, 2);
    number(AMF_VIDEO_ENCODER_NUM_TEMPORAL_ENHANCMENT_LAYERS, 2); number(AMF_VIDEO_ENCODER_QUALITY_PRESET, AMF_VIDEO_ENCODER_QUALITY_PRESET_BALANCED); number(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD, AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_LATENCY_CONSTRAINED_VBR);
    number(AMF_VIDEO_ENCODER_B_PIC_PATTERN, 3); number(AMF_VIDEO_ENCODER_MAX_CONSECUTIVE_BPICTURES, 3); number(AMF_VIDEO_ENCODER_PREENCODE_ENABLE, 1); number(AMF_VIDEO_ENCODER_CABAC_ENABLE, AMF_VIDEO_ENCODER_CABAC);
    number(AMF_VIDEO_ENCODER_IDR_PERIOD, 240); number(AMF_VIDEO_ENCODER_HEADER_INSERTION_SPACING, 5); number(AMF_VIDEO_ENCODER_INTRA_REFRESH_NUM_MBS_PER_SLOT, 255); number(AMF_VIDEO_ENCODER_OUTPUT_MODE, 1); number(AMF_VIDEO_ENCODER_QUERY_TIMEOUT, 50);
    number(AMF_VIDEO_ENCODER_INPUT_COLOR_PROFILE, AMF_VIDEO_CONVERTER_COLOR_PROFILE_709); number(AMF_VIDEO_ENCODER_OUTPUT_COLOR_PROFILE, AMF_VIDEO_CONVERTER_COLOR_PROFILE_709);
    number(AMF_VIDEO_ENCODER_INPUT_COLOR_PRIMARIES, 1); number(AMF_VIDEO_ENCODER_OUTPUT_COLOR_PRIMARIES, 1); number(AMF_VIDEO_ENCODER_INPUT_TRANSFER_CHARACTERISTIC, 1); number(AMF_VIDEO_ENCODER_OUTPUT_TRANSFER_CHARACTERISTIC, 1);
    number(AMF_VIDEO_ENCODER_TARGET_BITRATE, 6000000); number(AMF_VIDEO_ENCODER_PEAK_BITRATE, 6000001); number(AMF_VIDEO_ENCODER_VBV_BUFFER_SIZE, 735000); number(AMF_VIDEO_ENCODER_MAX_AU_SIZE, 0);
    // Settings of before amf-open-v1, which this encoder no longer touches: at their documented defaults.
    number(AMF_VIDEO_ENCODER_MAX_NUM_TEMPORAL_LAYERS, 1); number(AMF_VIDEO_ENCODER_SCANTYPE, 0); number(AMF_VIDEO_ENCODER_COLOR_BIT_DEPTH, 8); flag(AMF_VIDEO_ENCODER_B_REFERENCE_ENABLE, true); flag(AMF_VIDEO_ENCODER_ADAPTIVE_MINIGOP, false);
    for (const auto* name : {AMF_VIDEO_ENCODER_LOWLATENCY_MODE, AMF_VIDEO_ENCODER_ENFORCE_HRD}) flag(name, false);
    for (const auto* name : {AMF_VIDEO_ENCODER_PRE_ANALYSIS_ENABLE, AMF_VIDEO_ENCODER_RATE_CONTROL_SKIP_FRAME_ENABLE, AMF_VIDEO_ENCODER_FILLER_DATA_ENABLE, AMF_VIDEO_ENCODER_ENABLE_VBAQ, AMF_VIDEO_ENCODER_FULL_RANGE_COLOR, AMF_VIDEO_ENCODER_ENABLE_SMART_ACCESS_VIDEO}) flag(name, true);
    values_[AMF_VIDEO_ENCODER_FRAMESIZE] = amf::AMFVariant(AMFConstructSize(0, 0)); values_[AMF_VIDEO_ENCODER_FRAMERATE] = amf::AMFVariant(AMFConstructRate(30, 1));
    for (const auto& [name, value] : script.keeps) values_[name] = value;
  }
  ~Component() override { --seen.live; }
  AMF_RESULT AMF_STD_CALL QueryInterface(const amf::AMFGuid&, void**) override { return AMF_NO_INTERFACE; }
  using Stored<amf::AMFComponent>::SetProperty; using Stored<amf::AMFComponent>::GetProperty;
  AMF_RESULT AMF_STD_CALL SetProperty(const wchar_t* name, amf::AMFVariantStruct value) override {
    if (!initialized_) seen.asked.emplace_back(name);
    const auto& refused = initialized_ ? script.refuseLive : script.refuse;
    const bool holds = script.usageOnly < 0 || whole(AMF_VIDEO_ENCODER_USAGE, -1) == script.usageOnly;
    if (const auto at = refused.find(name); holds && at != refused.end()) {
      // The settings that go back to nothing said (colours) are taken: only what is asked for is refused.
      const std::wstring_view which(name); const bool words = which.find(L"ColorPrimaries") != which.npos || which.find(L"ColorTransfer") != which.npos;
      const bool nothing = value.type == amf::AMF_VARIANT_INT64 && (value.int64Value == -1 || (value.int64Value == 0 && words));
      if (!nothing) return at->second;
    }
    if (value.type == amf::AMF_VARIANT_INT64) if (const auto at = script.refuseValue.find({name, value.int64Value}); at != script.refuseValue.end()) return at->second;
    if (script.keeps.contains(name)) return AMF_OK;
    if (script.otherType.contains(name)) value = value.type == amf::AMF_VARIANT_BOOL ? static_cast<const amf::AMFVariantStruct&>(amf::AMFVariant(amf_int64(value.boolValue))) : static_cast<const amf::AMFVariantStruct&>(amf::AMFVariant(value.int64Value != 0));
    return Stored<amf::AMFComponent>::SetProperty(name, value);
  }
  AMF_RESULT AMF_STD_CALL GetProperty(const wchar_t* name, amf::AMFVariantStruct* value) const override { return script.hidden.contains(name) ? AMF_ACCESS_DENIED : Stored<amf::AMFComponent>::GetProperty(name, value); }
  amf_size AMF_STD_CALL GetPropertiesInfoCount() const override { return 0; }
  AMF_RESULT AMF_STD_CALL GetPropertyInfo(amf_size, const amf::AMFPropertyInfo**) const override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL GetPropertyInfo(const wchar_t* name, const amf::AMFPropertyInfo** info) const override { static const amf::AMFPropertyInfo full; if (!values_.contains(name)) return AMF_NOT_FOUND; *info = &full; return AMF_OK; }
  AMF_RESULT AMF_STD_CALL ValidateProperty(const wchar_t*, amf::AMFVariantStruct, amf::AMFVariantStruct*) const override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL Init(amf::AMF_SURFACE_FORMAT, amf_int32 width, amf_int32 height) override {
    if (const auto at = script.initialize.find(whole(AMF_VIDEO_ENCODER_USAGE, -1)); at != script.initialize.end() && at->second != AMF_OK) return at->second;
    const auto rate = values_[AMF_VIDEO_ENCODER_FRAMERATE].rateValue; rate_ = int(rate.num / std::max<amf_uint32>(1, rate.den));
    if ((script.initializeAbove && rate_ > script.initializeAbove) || (script.initializeWider && width > script.initializeWider)) return AMF_FAIL;
    if (std::find(seen.asked.begin(), seen.asked.end(), script.initializeWithout) != seen.asked.end()) return AMF_FAIL;
    width_ = width; height_ = height; initialized_ = true;
    for (const auto& [name, value] : script.settles) values_[name] = value;
    coder_ = open(width, height);
    if (script.headersGiven) {
      std::vector<host::Frame> first; const std::vector<uint8_t> grey(size_t(width) * height * 3 / 2, 128);
      open(width, height)->encode(grey.data(), 0, first);
      amf::AMFBufferPtr headers(new Buffer(parameterSets(first.front().bytes, true)));
      values_[AMF_VIDEO_ENCODER_EXTRADATA] = amf::AMFVariant(static_cast<amf::AMFInterface*>(headers));
    }
    return AMF_OK;
  }
  AMF_RESULT AMF_STD_CALL ReInit(amf_int32, amf_int32) override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL Terminate() override {
    for (const auto& one : waiting_) if (!one.surface->held()) ++seen.early;
    waiting_.clear(); coder_.reset(); return AMF_OK;
  }
  AMF_RESULT AMF_STD_CALL Drain() override { return AMF_OK; }
  AMF_RESULT AMF_STD_CALL Flush() override { return AMF_OK; }
  AMF_RESULT AMF_STD_CALL SubmitInput(amf::AMFData* data) override {
    auto* surface = dynamic_cast<Surface*>(data); if (!surface || !coder_) return AMF_INVALID_ARG;
    ++seen.submitted;
    const bool odd = seen.pictures >= script.from;
    if (surface->texture() && script.submitTexture != AMF_OK) return script.submitTexture;
    if (odd && script.submit != AMF_OK) return script.submit;
    for (const auto& [name, value] : values_) { if (value.type == amf::AMF_VARIANT_INT64) seen.held[name] = value.int64Value; if (value.type == amf::AMF_VARIANT_RATE && name == AMF_VIDEO_ENCODER_FRAMERATE) seen.pace = value.rateValue; }
    const bool key = surface->asked(AMF_VIDEO_ENCODER_FORCE_PICTURE_TYPE) == AMF_VIDEO_ENCODER_PICTURE_TYPE_IDR;
    if (key) { ++seen.keys; coder_->requestKeyFrame(); }
    if (surface->texture()) ++seen.textures;
    ++seen.pictures; due_ = Clock::now() + std::chrono::milliseconds(script.codingMs);
    pending_.clear();
    const bool never = (odd && (script.output == Output::none || script.output == Output::late || script.output == Output::lost)) || (script.texturesSilent && surface->texture());
    waiting_.push_back({amf::AMFInterfacePtr_T<Surface>(surface), odd, never});
    if (odd && script.output == Output::late) return AMF_NEED_MORE_INPUT;
    if (odd && script.output == Output::lost) lost_ = true;
    return AMF_OK;
  }
  // The card reads the picture when it codes it, not when it is given.
  bool code(Surface& surface, bool odd) {
    if (!surface.held()) { ++seen.early; return false; }
    const auto picture = surface.nv12(); std::vector<host::Frame> coded;
    coder_->encode(picture.data(), uint64_t(surface.GetPts()) / 10, coded);
    auto bytes = coded.front().bytes; auto pts = surface.GetPts(); amf_int64 type = coded.front().key ? AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE_IDR : AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE_P;
    // A driver puts parameter sets where it was told to.
    if (coded.front().key && (!surface.asked(AMF_VIDEO_ENCODER_INSERT_SPS) || !surface.asked(AMF_VIDEO_ENCODER_INSERT_PPS))) bytes = parameterSets(bytes, false);
    if (odd) switch (script.output) {
      case Output::garbage: bytes.assign(64, 0x5a); break;
      case Output::empty: bytes.clear(); break;
      case Output::predicted: if (coded.front().key) { bytes = {0, 0, 0, 1, 0x41, 0x9a, 0x02, 0x04}; type = AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE_P; } break;
      case Output::bPicture: type = AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE_B; break;
      case Output::otherSize: { std::vector<host::Frame> other; const std::vector<uint8_t> grey(size_t(width_) * (height_ + 16) * 3 / 2, 128); open(width_, height_ + 16)->encode(grey.data(), 0, other); bytes = other.front().bytes; break; }
      case Output::otherProfile: for (size_t i = 0; i + 4 < bytes.size(); ++i) if (!bytes[i] && !bytes[i + 1] && bytes[i + 2] == 1 && (bytes[i + 3] & 31) == 7) { bytes[i + 4] = 77; break; } break;
      case Output::noHeaders: bytes = parameterSets(bytes, false); break;
      case Output::wrongTime: pts += 1; break;
      case Output::twice: add(bytes, pts, type); break;
      case Output::good: case Output::lost: case Output::none: case Output::late: break;
    }
    add(std::move(bytes), pts, type); return true;
  }
  AMF_RESULT AMF_STD_CALL QueryOutput(amf::AMFData** data) override {
    if (lost_) return AMF_DIRECTX_FAILED;
    if (seen.pictures > script.from && script.query != AMF_OK) return script.query;
    if (!waiting_.empty() && !waiting_.front().never && Clock::now() >= due_) {
      const auto next = waiting_.front(); waiting_.erase(waiting_.begin());
      if (!code(*next.surface, next.odd)) return AMF_FAIL;
    }
    if (pending_.empty()) return AMF_REPEAT;
    *data = pending_.front(); (*data)->Acquire(); pending_.erase(pending_.begin()); return AMF_OK;
  }
  amf::AMFContext* AMF_STD_CALL GetContext() override { return nullptr; }
  AMF_RESULT AMF_STD_CALL SetOutputDataAllocatorCB(amf::AMFDataAllocatorCB*) override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL GetCaps(amf::AMFCaps** caps) override { *caps = new Caps; (*caps)->Acquire(); return AMF_OK; }
  AMF_RESULT AMF_STD_CALL Optimize(amf::AMFComponentOptimizationCallback*) override { return AMF_NOT_IMPLEMENTED; }
 private:
  std::unique_ptr<host::EncoderImplementation> open(int width, int height) const {
    host::X264Settings settings; settings.threads = 1; settings.parameters = script.stream;
    // The level it was given, raised where the picture needs a higher one.
    const auto needed = host::gpu::amf_detail::selectLevel(uint32_t(width), uint32_t(height), uint32_t(rate_), 1, 1, 0);
    settings.parameters.emplace_back("level", std::to_string(std::max(whole(AMF_VIDEO_ENCODER_PROFILE_LEVEL, 0), needed ? needed->value : 0)));
    return host::createX264Encoder(width, height, std::min(rate_, 60), host::encoderMinimumBitrate * 4, settings);
  }
  // Only the SPS and PPS of an access unit, or all but them.
  static std::vector<uint8_t> parameterSets(const std::vector<uint8_t>& unit, bool wanted) {
    std::vector<uint8_t> out; std::vector<size_t> starts;
    for (size_t i = 0; i + 3 < unit.size(); ++i) if (!unit[i] && !unit[i + 1] && unit[i + 2] == 1) { starts.push_back(i); i += 2; }
    for (size_t k = 0; k < starts.size(); ++k) {
      const size_t end = k + 1 < starts.size() ? starts[k + 1] : unit.size(); const int type = unit[starts[k] + 3] & 31;
      if ((type == 7 || type == 8) == wanted) out.insert(out.end(), unit.begin() + ptrdiff_t(starts[k]), unit.begin() + ptrdiff_t(end));
    }
    return out;
  }
  void add(std::vector<uint8_t> bytes, amf_pts pts, amf_int64 type) {
    amf::AMFBufferPtr buffer(new Buffer(std::move(bytes))); buffer->SetPts(pts);
    if (!script.typeUnsaid) (void)buffer->SetProperty(AMF_VIDEO_ENCODER_OUTPUT_DATA_TYPE, type);
    pending_.push_back(buffer);
  }
  struct Waiting { amf::AMFInterfacePtr_T<Surface> surface; bool odd, never; };
  std::vector<Waiting> waiting_;
  bool initialized_ = false, lost_ = false; int width_ = 0, height_ = 0, rate_ = 0;
  std::unique_ptr<host::EncoderImplementation> coder_; std::vector<amf::AMFBufferPtr> pending_; Clock::time_point due_{};
};
class Context final : public Stored<amf::AMFContext> {
 public:
  AMF_RESULT AMF_STD_CALL QueryInterface(const amf::AMFGuid&, void**) override { return AMF_NO_INTERFACE; }
  AMF_RESULT AMF_STD_CALL Terminate() override { return AMF_OK; }
  AMF_RESULT AMF_STD_CALL InitDX11(void* device, amf::AMF_DX_VERSION) override { if (script.device != AMF_OK) return script.device; device_ = device; return AMF_OK; }
  void* AMF_STD_CALL GetDX11Device(amf::AMF_DX_VERSION) override { return device_; }
  AMF_RESULT AMF_STD_CALL AllocSurface(amf::AMF_MEMORY_TYPE type, amf::AMF_SURFACE_FORMAT format, amf_int32 width, amf_int32 height, amf::AMFSurface** surface) override {
    if (script.allocate != AMF_OK) return script.allocate;
    if (type != amf::AMF_MEMORY_HOST || format != amf::AMF_SURFACE_NV12) return AMF_NOT_SUPPORTED;
    *surface = new Surface(width, height); (*surface)->Acquire(); return AMF_OK;
  }
  AMF_RESULT AMF_STD_CALL CreateSurfaceFromDX11Native(void* texture, amf::AMFSurface** surface, amf::AMFSurfaceObserver*) override {
    if (script.wrap != AMF_OK) return script.wrap;
    D3D11_TEXTURE2D_DESC description{}; static_cast<ID3D11Texture2D*>(texture)->GetDesc(&description);
    *surface = new Surface(static_cast<ID3D11Texture2D*>(texture), int(description.Width), int(description.Height)); (*surface)->Acquire(); return AMF_OK;
  }
  // Nothing below is used by the Host.
  AMF_RESULT AMF_STD_CALL InitDX9(void*) override { return AMF_NOT_IMPLEMENTED; } void* AMF_STD_CALL GetDX9Device(amf::AMF_DX_VERSION) override { return nullptr; }
  AMF_RESULT AMF_STD_CALL LockDX9() override { return AMF_NOT_IMPLEMENTED; } AMF_RESULT AMF_STD_CALL UnlockDX9() override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL LockDX11() override { return AMF_NOT_IMPLEMENTED; } AMF_RESULT AMF_STD_CALL UnlockDX11() override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL InitOpenCL(void*) override { return AMF_NOT_IMPLEMENTED; } void* AMF_STD_CALL GetOpenCLContext() override { return nullptr; }
  void* AMF_STD_CALL GetOpenCLCommandQueue() override { return nullptr; } void* AMF_STD_CALL GetOpenCLDeviceID() override { return nullptr; }
  AMF_RESULT AMF_STD_CALL GetOpenCLComputeFactory(amf::AMFComputeFactory**) override { return AMF_NOT_IMPLEMENTED; } AMF_RESULT AMF_STD_CALL InitOpenCLEx(amf::AMFComputeDevice*) override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL LockOpenCL() override { return AMF_NOT_IMPLEMENTED; } AMF_RESULT AMF_STD_CALL UnlockOpenCL() override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL InitOpenGL(amf_handle, amf_handle, amf_handle) override { return AMF_NOT_IMPLEMENTED; } amf_handle AMF_STD_CALL GetOpenGLContext() override { return nullptr; }
  amf_handle AMF_STD_CALL GetOpenGLDrawable() override { return nullptr; } AMF_RESULT AMF_STD_CALL LockOpenGL() override { return AMF_NOT_IMPLEMENTED; } AMF_RESULT AMF_STD_CALL UnlockOpenGL() override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL InitXV(void*) override { return AMF_NOT_IMPLEMENTED; } void* AMF_STD_CALL GetXVDevice() override { return nullptr; }
  AMF_RESULT AMF_STD_CALL LockXV() override { return AMF_NOT_IMPLEMENTED; } AMF_RESULT AMF_STD_CALL UnlockXV() override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL InitGralloc(void*) override { return AMF_NOT_IMPLEMENTED; } void* AMF_STD_CALL GetGrallocDevice() override { return nullptr; }
  AMF_RESULT AMF_STD_CALL LockGralloc() override { return AMF_NOT_IMPLEMENTED; } AMF_RESULT AMF_STD_CALL UnlockGralloc() override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL AllocBuffer(amf::AMF_MEMORY_TYPE, amf_size, amf::AMFBuffer**) override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL AllocAudioBuffer(amf::AMF_MEMORY_TYPE, amf::AMF_AUDIO_FORMAT, amf_int32, amf_int32, amf_int32, amf::AMFAudioBuffer**) override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL CreateBufferFromHostNative(void*, amf_size, amf::AMFBuffer**, amf::AMFBufferObserver*) override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL CreateSurfaceFromHostNative(amf::AMF_SURFACE_FORMAT, amf_int32, amf_int32, amf_int32, amf_int32, void*, amf::AMFSurface**, amf::AMFSurfaceObserver*) override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL CreateSurfaceFromDX9Native(void*, amf::AMFSurface**, amf::AMFSurfaceObserver*) override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL CreateSurfaceFromOpenGLNative(amf::AMF_SURFACE_FORMAT, amf_handle, amf::AMFSurface**, amf::AMFSurfaceObserver*) override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL CreateSurfaceFromGrallocNative(amf_handle, amf::AMFSurface**, amf::AMFSurfaceObserver*) override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL CreateSurfaceFromOpenCLNative(amf::AMF_SURFACE_FORMAT, amf_int32, amf_int32, void**, amf::AMFSurface**, amf::AMFSurfaceObserver*) override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL CreateBufferFromOpenCLNative(void*, amf_size, amf::AMFBuffer**) override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL GetCompute(amf::AMF_MEMORY_TYPE, amf::AMFCompute**) override { return AMF_NOT_IMPLEMENTED; }
 private:
  void* device_ = nullptr;
};
class Factory final : public amf::AMFFactory {
 public:
  AMF_RESULT AMF_STD_CALL CreateContext(amf::AMFContext** context) override { if (script.context != AMF_OK) return script.context; *context = new Context; (*context)->Acquire(); return AMF_OK; }
  AMF_RESULT AMF_STD_CALL CreateComponent(amf::AMFContext*, const wchar_t* id, amf::AMFComponent** component) override {
    if (script.component != AMF_OK) return script.component;
    if (Name(id) != AMFVideoEncoderVCE_AVC) return AMF_NOT_SUPPORTED;
    *component = new Component; (*component)->Acquire(); return AMF_OK;
  }
  AMF_RESULT AMF_STD_CALL SetCacheFolder(const wchar_t*) override { return AMF_NOT_IMPLEMENTED; }
  const wchar_t* AMF_STD_CALL GetCacheFolder() override { return L""; }
  AMF_RESULT AMF_STD_CALL GetDebug(amf::AMFDebug**) override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL GetTrace(amf::AMFTrace**) override { return AMF_NOT_IMPLEMENTED; }
  AMF_RESULT AMF_STD_CALL GetPrograms(amf::AMFPrograms**) override { return AMF_NOT_IMPLEMENTED; }
};
inline Factory factory;
}
