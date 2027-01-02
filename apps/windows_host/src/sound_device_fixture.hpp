#pragma once
// Windows' sound devices for a test, substituted: a device enumerator registered as a class object of this process, which
// CoCreateInstance finds before the one in the registry. A capture (media.cpp Loopback) then opens the device made here, or
// finds that there is none. Nothing of this PC's sound is opened, played or changed. Made on a thread of the MTA; every
// capture has to be over before it goes. Process loopback asks Windows by another way and is not substituted.
#include "media.hpp"
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <wrl/implements.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace soundfixture {
struct State {
  std::atomic<bool> device{false};  // Windows has a default render endpoint
  std::atomic<unsigned> asked{0};   // how often it was asked for one
  // The next packet handed out lies in memory that is given back already, as Windows does it while a device goes.
  std::atomic<bool> takesBack{false};
  // What plays counts: every 10 ms since `made` has its own number, which is the value of all its samples (numberOf). A
  // capture that is opened again goes on with the number of that moment, so a number that is missing was not captured.
  std::atomic<bool> counts{false}; const std::chrono::steady_clock::time_point made = std::chrono::steady_clock::now();
  static constexpr int steps = 4, numbers = 8000;  // s16 steps from one number to the next; 80 s until they begin again
  std::mutex mutex; IMMNotificationClient* watch = nullptr;
};
using Shared = std::shared_ptr<State>;
// The number of a PCM packet (a media packet of the capture); -1 where its samples are not all of one.
inline int numberOf(const std::vector<uint8_t>& packet) {
  if (packet.size() < 16) return -1;
  const auto at = [&](size_t i) { return int(int16_t(packet[i] | packet[i + 1] << 8)) / State::steps; }; const int first = at(packet.size() - 4);
  for (size_t i = 12; i + 1 < packet.size(); i += 2) if (at(i) != first) return -1;
  return first;
}
template <class Interface> using Object = Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, Interface>;

using Began = std::shared_ptr<std::chrono::steady_clock::time_point>;

// One packet of 10 ms for every 10 ms since its client was started, all of the same sample, until the device goes.
class Capture final : public Object<IAudioCaptureClient> {
 public:
  Capture(Shared state, Began began) : state_(std::move(state)), began_(std::move(began)) {}
  HRESULT STDMETHODCALLTYPE GetNextPacketSize(UINT32* frames) override {
    if (!state_->device) return AUDCLNT_E_DEVICE_INVALIDATED;
    *frames = std::chrono::steady_clock::now() - *began_ >= std::chrono::milliseconds(10) * (taken_ + 1) ? 480 : 0; return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetBuffer(BYTE** data, UINT32* frames, DWORD* flags, UINT64* device, UINT64* position) override {
    if (!state_->device) return AUDCLNT_E_DEVICE_INVALIDATED;
    if (state_->counts) std::fill(samples_.begin(), samples_.end(), (float(((*began_ - state_->made) / std::chrono::milliseconds(10) + taken_) % State::numbers * State::steps) + 1.5f) / 32767.0f);
    *data = reinterpret_cast<BYTE*>(samples_.data()); *frames = 480; *flags = 0;
    if (state_->takesBack.exchange(false)) { static void* const gone = VirtualAlloc(nullptr, 4096, MEM_RESERVE, PAGE_NOACCESS); *data = static_cast<BYTE*>(gone); }
    if (device) *device = 0;
    if (position) *position = 0;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE ReleaseBuffer(UINT32) override { ++taken_; return S_OK; }
 private:
  Shared state_; std::vector<float> samples_ = std::vector<float>(480 * 2, 0.25f);
  const Began began_; int64_t taken_ = 0;
};
class Client final : public Object<IAudioClient> {
 public:
  explicit Client(Shared state) : state_(std::move(state)) {}
  HRESULT STDMETHODCALLTYPE Initialize(AUDCLNT_SHAREMODE, DWORD, REFERENCE_TIME, REFERENCE_TIME, const WAVEFORMATEX*, LPCGUID) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE GetBufferSize(UINT32*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetStreamLatency(REFERENCE_TIME*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetCurrentPadding(UINT32*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE IsFormatSupported(AUDCLNT_SHAREMODE, const WAVEFORMATEX*, WAVEFORMATEX**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetMixFormat(WAVEFORMATEX** format) override {
    *format = static_cast<WAVEFORMATEX*>(CoTaskMemAlloc(sizeof(WAVEFORMATEX))); if (!*format) return E_OUTOFMEMORY;
    **format = {WAVE_FORMAT_IEEE_FLOAT, 2, 48000, 48000 * 8, 8, 32, 0}; return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetDevicePeriod(REFERENCE_TIME*, REFERENCE_TIME*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE Start() override { *began_ = std::chrono::steady_clock::now(); return S_OK; }
  HRESULT STDMETHODCALLTYPE Stop() override { return S_OK; }
  HRESULT STDMETHODCALLTYPE Reset() override { return S_OK; }
  HRESULT STDMETHODCALLTYPE SetEventHandle(HANDLE) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE GetService(REFIID iid, void** service) override { return Microsoft::WRL::Make<Capture>(state_, began_)->QueryInterface(iid, service); }
 private:
  Shared state_; const Began began_ = std::make_shared<std::chrono::steady_clock::time_point>(std::chrono::steady_clock::now());
};
class Device final : public Object<IMMDevice> {
 public:
  explicit Device(Shared state) : state_(std::move(state)) {}
  HRESULT STDMETHODCALLTYPE Activate(REFIID iid, DWORD, PROPVARIANT*, void** object) override { return Microsoft::WRL::Make<Client>(state_)->QueryInterface(iid, object); }
  HRESULT STDMETHODCALLTYPE OpenPropertyStore(DWORD, IPropertyStore**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetId(LPWSTR*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetState(DWORD*) override { return E_NOTIMPL; }
 private:
  Shared state_;
};
class Enumerator final : public Object<IMMDeviceEnumerator> {
 public:
  explicit Enumerator(Shared state) : state_(std::move(state)) {}
  HRESULT STDMETHODCALLTYPE EnumAudioEndpoints(EDataFlow, DWORD, IMMDeviceCollection**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetDefaultAudioEndpoint(EDataFlow, ERole, IMMDevice** device) override {
    ++state_->asked; if (!state_->device) return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    return Microsoft::WRL::Make<Device>(state_).CopyTo(device);
  }
  HRESULT STDMETHODCALLTYPE GetDevice(LPCWSTR, IMMDevice**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE RegisterEndpointNotificationCallback(IMMNotificationClient* client) override { std::lock_guard lock(state_->mutex); state_->watch = client; return S_OK; }
  HRESULT STDMETHODCALLTYPE UnregisterEndpointNotificationCallback(IMMNotificationClient*) override { std::lock_guard lock(state_->mutex); state_->watch = nullptr; return S_OK; }
 private:
  Shared state_;
};
class Factory final : public Object<IClassFactory> {
 public:
  explicit Factory(Shared state) : state_(std::move(state)) {}
  HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID iid, void** object) override { return outer ? CLASS_E_NOAGGREGATION : Microsoft::WRL::Make<Enumerator>(state_)->QueryInterface(iid, object); }
  HRESULT STDMETHODCALLTYPE LockServer(BOOL) override { return S_OK; }
 private:
  Shared state_;
};

class Devices {
 public:
  Devices() {
    host::check(CoRegisterClassObject(__uuidof(MMDeviceEnumerator), Microsoft::WRL::Make<Factory>(state).Get(), CLSCTX_INPROC_SERVER, REGCLS_MULTIPLEUSE, &registration_), "Substituted sound devices");
    // What a capture will get has to be the enumerator made here, or the test would listen to this PC.
    host::Com<IMMDeviceEnumerator> found; host::Com<IMMDevice> device;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&found)))) (void)found->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    if (state->asked != 1) { CoRevokeClassObject(registration_); throw std::runtime_error("This PC's own sound devices were not substituted"); }
  }
  ~Devices() { CoRevokeClassObject(registration_); }
  Devices(const Devices&) = delete; Devices& operator=(const Devices&) = delete;
  // Windows tells whoever watches that the default device is another one now.
  void changed() { std::lock_guard lock(state->mutex); if (state->watch) state->watch->OnDefaultDeviceChanged(eRender, eConsole, L"substituted"); }
  const Shared state = std::make_shared<State>();
 private:
  DWORD registration_ = 0;
};
}
