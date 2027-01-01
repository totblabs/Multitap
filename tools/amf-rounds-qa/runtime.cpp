// A made-up amfrt64.dll for rounds.cpp: the interfaces of AMD's public headers over gpu_h264_amf_fake.hpp, in a library that is loaded and let go as
// AMD's is. Two things are added to that one: a thread of the runtime's own that reads each picture from its texture, as a card does, while the Host goes on;
// and what the Host must not rely on (plan.hpp: a thread that is late, an object left on the device). It says nothing about what AMD's driver does.
#include "media.hpp"
#include "gpu_h264_policy.hpp"
#include "gpu_h264_amf_policy.hpp"
#include <core/Factory.h>
#include <core/Version.h>
#include <components/VideoEncoderVCE.h>
#include <d3d11.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>
#include "plan.hpp"
// The fake's classes are closed: this program stands on them.
#define final
#define private public
#include "gpu_h264_amf_fake.hpp"
#undef private
#undef final

namespace {
Plan* plan = nullptr; Plan nobody;
template<class T> using Com = Microsoft::WRL::ComPtr<T>;
int upTo(int most) { static std::atomic<uint64_t> state{uint64_t(GetTickCount64()) * 2654435761u}; uint64_t x = state.fetch_add(0x9E3779B97F4A7C15ull) + 0x9E3779B97F4A7C15ull; x = (x ^ x >> 30) * 0xBF58476D1CE4E5B9ull; x = (x ^ x >> 27) * 0x94D049BB133111EBull; x ^= x >> 31; return most > 0 ? int(x % uint64_t(most + 1)) : 0; }

// The thread of one encoder. CreateThread, not std::thread: that one holds the library until the thread is over.
struct Card {
  struct Work { amf::AMFInterfacePtr_T<fakeamf::Surface> surface; ID3D11Texture2D* texture; };
  std::mutex mutex; std::deque<Work> work; bool over = false; int busy = 0; HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr), thread = nullptr; std::atomic<int> users{2};
  void release() { if (--users == 0) { CloseHandle(wake); delete this; } }
  static DWORD WINAPI run(void* self) { auto* card = static_cast<Card*>(self); card->live(); card->release(); return 0; }
  // As the card reads it: the texture itself, which the Host has to keep until the encoder has given the picture or is closed.
  static void look(ID3D11Texture2D* texture) {
    Com<ID3D11Device> device; Com<ID3D11DeviceContext> context; texture->GetDevice(&device); device->GetImmediateContext(&context);
    D3D11_TEXTURE2D_DESC description{}; texture->GetDesc(&description); description.Usage = D3D11_USAGE_STAGING; description.BindFlags = 0; description.CPUAccessFlags = D3D11_CPU_ACCESS_READ; description.MiscFlags = 0;
    Com<ID3D11Texture2D> copy; if (FAILED(device->CreateTexture2D(&description, nullptr, &copy))) return;
    context->CopyResource(copy.Get(), texture); D3D11_MAPPED_SUBRESOURCE mapped{}; if (FAILED(context->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return;
    volatile uint32_t sum = 0; for (UINT y = 0; y < description.Height; y += 16) sum = sum + static_cast<const uint8_t*>(mapped.pData)[size_t(y) * mapped.RowPitch]; context->Unmap(copy.Get(), 0);
  }
  void live() {
    for (;;) {
      Work one{};
      { std::lock_guard lock(mutex); if (!work.empty()) { one = work.front(); work.pop_front(); } else if (over) return; }
      if (!one.surface) { WaitForSingleObject(wake, 50); continue; }
      if (const int ms = upTo(plan->readMs)) Sleep(DWORD(ms));
      if (one.texture) look(one.texture); ++plan->read; one.surface = nullptr;
      std::lock_guard lock(mutex); --busy;
    }
  }
  static DWORD WINAPI late(void* self) { auto* card = static_cast<Card*>(self); card->live(); Sleep(DWORD(plan->lateMs)); ++plan->lateCalls; card->release(); return 0; }
  void start() { thread = CreateThread(nullptr, 0, plan->lateMs > 0 ? late : run, this, 0, nullptr); if (!thread) --users; }
  void give(fakeamf::Surface* surface) { { std::lock_guard lock(mutex); work.push_back({amf::AMFInterfacePtr_T<fakeamf::Surface>(surface), surface->texture_}); ++busy; } SetEvent(wake); }
  bool idle() { std::lock_guard lock(mutex); return !busy; }
  // What it has is read to its end first. Late: only code of the runtime still runs after this, nothing of the Host is touched.
  void end() {
    { std::lock_guard lock(mutex); over = true; if (plan->lateMs > 0) { busy -= int(work.size()); work.clear(); } } SetEvent(wake);
    if (thread) { if (plan->lateMs <= 0) WaitForSingleObject(thread, INFINITE); else while (!idle()) Sleep(1); CloseHandle(thread); thread = nullptr; } release();
  }
};
class Encoder : public fakeamf::Component {
 public:
  using fakeamf::Component::SetProperty; using fakeamf::Component::GetProperty;
  Encoder() { ++plan->opened; }
  ~Encoder() override { if (card_) { card_->end(); card_ = nullptr; } ++plan->closed; }
  AMF_RESULT AMF_STD_CALL Init(amf::AMF_SURFACE_FORMAT format, amf_int32 width, amf_int32 height) override {
    Sleep(DWORD(upTo(plan->initMs))); if (plan->fails == failsInit) return AMF_FAIL;
    const auto result = fakeamf::Component::Init(format, width, height); if (result == AMF_OK && !card_) { card_ = new Card; card_->start(); } return result;
  }
  AMF_RESULT AMF_STD_CALL SubmitInput(amf::AMFData* data) override {
    ++plan->submitted; const bool now = count_++ >= plan->failsFrom; if (now && plan->fails == failsSubmit) return AMF_FAIL;
    const auto result = fakeamf::Component::SubmitInput(data); if (result == AMF_OK) if (auto* surface = dynamic_cast<fakeamf::Surface*>(data)) card_->give(surface); return result;
  }
  AMF_RESULT AMF_STD_CALL QueryOutput(amf::AMFData** data) override {
    if (count_ > plan->failsFrom) { if (plan->fails == failsQuery) return AMF_FAIL; if (plan->fails == failsLost) return AMF_DIRECTX_FAILED; if (plan->fails == failsNever) return AMF_REPEAT; }
    if (!card_->idle()) return AMF_REPEAT;
    const int before = fakeamf::seen.early; const auto result = fakeamf::Component::QueryOutput(data); plan->lost += fakeamf::seen.early - before; return result;
  }
  AMF_RESULT AMF_STD_CALL Terminate() override {
    if (!waiting_.empty()) ++plan->heldAtEnd;
    if (card_) { card_->end(); card_ = nullptr; }
    const int before = fakeamf::seen.early; const auto result = fakeamf::Component::Terminate(); plan->lost += fakeamf::seen.early - before; return result;
  }
 private:
  Card* card_ = nullptr; int count_ = 0;
};
// What a driver might put on a device it was given.
const GUID mine{0x2d1f7f0c, 0x7e35, 0x4b6e, {0xa1, 0x0c, 0x5b, 0x0f, 0x62, 0x9d, 0x33, 0x41}};
class Left : public IUnknown {
 public:
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** result) override { if (id != __uuidof(IUnknown)) { *result = nullptr; return E_NOINTERFACE; } AddRef(); *result = this; return S_OK; }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
  ULONG STDMETHODCALLTYPE Release() override { const auto left = --references_; if (!left) delete this; return left; }
  virtual ~Left() = default;
 private:
  std::atomic<ULONG> references_{0};
};
class Context : public fakeamf::Context {
 public:
  AMF_RESULT AMF_STD_CALL InitDX11(void* device, amf::AMF_DX_VERSION version) override {
    const auto result = fakeamf::Context::InitDX11(device, version); if (result != AMF_OK) return result;
    held_ = static_cast<ID3D11Device*>(device);
    if (plan->leaves) { Com<IUnknown> old; UINT size = sizeof(IUnknown*); if (SUCCEEDED(held_->GetPrivateData(mine, &size, old.GetAddressOf())) && old) ++plan->found; else { Com<Left> left(new Left); (void)held_->SetPrivateDataInterface(mine, left.Get()); } }
    return AMF_OK;
  }
  AMF_RESULT AMF_STD_CALL Terminate() override { held_.Reset(); return fakeamf::Context::Terminate(); }
 private:
  Com<ID3D11Device> held_;
};
class Factory : public fakeamf::Factory {
 public:
  AMF_RESULT AMF_STD_CALL CreateContext(amf::AMFContext** context) override { *context = new Context; (*context)->Acquire(); return AMF_OK; }
  AMF_RESULT AMF_STD_CALL CreateComponent(amf::AMFContext*, const wchar_t*, amf::AMFComponent** component) override { *component = new Encoder; (*component)->Acquire(); return AMF_OK; }
};
Factory factory;
}
extern "C" __declspec(dllexport) AMF_RESULT RoundsVersion(amf_uint64* version) { *version = AMF_FULL_VERSION; return AMF_OK; }
extern "C" __declspec(dllexport) AMF_RESULT RoundsInit(amf_uint64, amf::AMFFactory** result) { fakeamf::script.headersGiven = false; *result = &factory; return AMF_OK; }
BOOL WINAPI DllMain(HINSTANCE, DWORD reason, void*) {
  if (reason == DLL_PROCESS_ATTACH) { wchar_t text[32]{}; plan = GetEnvironmentVariableW(L"AMF_ROUNDS_PLAN", text, 32) ? reinterpret_cast<Plan*>(uintptr_t(_wcstoui64(text, nullptr, 10))) : &nobody; ++plan->loads; }
  if (reason == DLL_PROCESS_DETACH) ++plan->unloads;
  return TRUE;
}
