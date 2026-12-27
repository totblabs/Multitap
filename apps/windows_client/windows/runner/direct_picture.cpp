#include "direct_picture.h"
#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_3.h>
#include <algorithm>
#include <utility>
#pragma comment(lib, "dcomp.lib")

namespace multitap {
using Microsoft::WRL::ComPtr;
namespace {
using Clock = std::chrono::steady_clock;
double Ms(Clock::time_point from) { return std::chrono::duration<double, std::milli>(Clock::now() - from).count(); }
}  // namespace

struct DirectPicture::Stage {
  std::shared_ptr<gpu::Device> shared;  // the pictures' own device (GPU path)
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  ComPtr<IDXGIFactory2> factory;
  ComPtr<IDXGISwapChain2> chain, handle;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint32_t width = 0, height = 0, handleWidth = 0, handleHeight = 0;
  HANDLE ready = nullptr;  // the chain takes the next picture
  bool may = false;        // `ready` was seen and not used yet
  ComPtr<IDCompositionDevice> composition;
  ComPtr<IDCompositionTarget> target;
  ComPtr<IDCompositionVisual> root, picture, grip;
  HWND top = nullptr;
  bool up = false;
  uint64_t change = 0, handleChange = 0;
  std::shared_ptr<Source> source;

  void DropChain() {
    if (ready) { CloseHandle(ready); ready = nullptr; }
    chain.Reset(); handle.Reset(); width = height = handleWidth = handleHeight = 0; may = false;
  }
  void DropDevice() { DropChain(); if (context) context->Flush(); context.Reset(); device.Reset(); factory.Reset(); shared.reset(); format = DXGI_FORMAT_UNKNOWN; }
  void Hide() {
    up = false;
    if (target) target->SetRoot(nullptr);
    if (picture) picture->SetContent(nullptr);  // (lets go of the chain)
    if (composition) composition->Commit();
  }
  void Drop() {
    Hide(); root.Reset(); picture.Reset(); grip.Reset(); target.Reset(); composition.Reset(); top = nullptr; DropDevice();
  }
};

void DirectPicture::Wake() { if (wake_) SetEvent(wake_); }

bool DirectPicture::Show(HWND top, POINT at, uint32_t width, uint32_t height, Source source, Image handle) {
  if (!top || !width || !height || !source.take || !source.look || !source.route || !source.ask || !source.flutterTakes || !source.gone) return false;
  std::shared_ptr<Source> before;  // (let go of outside the lock)
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stop_ || over_) return false;
    if (!wake_ && !(wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr))) return false;
    before = std::move(want_.source);
    want_ = {true, want_.change + 1, top, at, width, height, std::make_shared<Source>(std::move(source))};
    handle_ = std::make_shared<Image>(std::move(handle)); ++handle_change_;
    if (!thread_.joinable()) thread_ = std::thread([this] { Run(); });
  }
  Wake();
  return true;
}
void DirectPicture::Handle(Image handle) {
  { std::lock_guard<std::mutex> lock(mutex_); if (!want_.on) return; handle_ = std::make_shared<Image>(std::move(handle)); ++handle_change_; }
  Wake();
}
void DirectPicture::Leave() {
  std::shared_ptr<Source> before;  // (the stream's pictures, and with them its device, are not kept)
  { std::lock_guard<std::mutex> lock(mutex_); if (!want_.on) return; want_.on = false; ++want_.change; before = std::move(want_.source); }
  Wake();
}
void DirectPicture::Close() {
  { std::lock_guard<std::mutex> lock(mutex_); stop_ = true; want_.on = false; }
  Wake();
  if (thread_.joinable()) thread_.join();
  if (wake_) { CloseHandle(wake_); wake_ = nullptr; }
}

// Not S_OK: the card was reset, or its driver replaced, and nothing that was made on this device works any more.
HRESULT DirectPicture::Gone(ID3D11Device* device) const { return fail_at_ == kLost ? E_FAIL : device->GetDeviceRemovedReason(); }

void DirectPicture::Fail(Stage& stage, int step, HRESULT why) {
  // A card that goes away fails whichever call comes next.
  const bool lost = stage.device && FAILED(Gone(stage.device.Get()));
  std::shared_ptr<Source> before;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stats_.failure = FAILED(why) ? why : E_FAIL; stats_.step = step;
    if (!lost || ++lost_ >= kLostMost) over_ = true;
    // (Another stream, or another place, that was asked for meanwhile is tried for itself.)
    if (over_ || want_.change == stage.change) { want_.on = false; ++want_.change; before = std::move(want_.source); }
  }
  HandOver(stage);
  stage.Drop();
}

// Flutter draws the newest picture, then this one goes. Its second take says that what it drew after the first is in the window.
void DirectPicture::HandOver(Stage& stage) {
  const auto source = std::exchange(stage.source, nullptr);
  showing_ = false;
  const bool up = stage.up;
  const auto began = Clock::now();
  bool late = false;
  if (source) {
    const uint64_t before = source->flutterTakes();
    source->route(nullptr);  // (asks Flutter)
    for (uint64_t asked = 0; up;) {
      const uint64_t taken = source->flutterTakes() - before;
      if (taken >= 2) break;
      if (taken > asked) { asked = taken; source->ask(); }
      const bool gone = source->gone();
      if (Clock::now() - began >= (gone ? kEnded : kHandover)) { late = !gone; break; }
      { std::lock_guard<std::mutex> lock(mutex_); if (stop_) break; }
      Sleep(1);
    }
  }
  stage.Hide();
  std::lock_guard<std::mutex> lock(mutex_);
  up_ = false;
  if (up) { ++stats_.left; if (late) ++stats_.late; stats_.leaveMs = Ms(began); }
}

// Copies the picture into the chain and presents it.
bool DirectPicture::Picture(Stage& stage, const DecodedFrame& frame) {
  const auto began = Clock::now();
  ComPtr<ID3D11Texture2D> back;
  HRESULT hr = fail_at_ == kCopy ? E_FAIL : stage.chain->GetBuffer(0, IID_PPV_ARGS(&back));
  if (FAILED(hr)) { Fail(stage, kCopy, hr); return false; }
  // The converter finished a GPU picture before it was published, on this very device.
  if (frame.gpu) { const D3D11_BOX all{0, 0, 0, stage.width, stage.height, 1}; stage.context->CopySubresourceRegion(back.Get(), 0, 0, 0, 0, frame.gpu->texture.Get(), 0, &all); }
  else stage.context->UpdateSubresource(back.Get(), 0, nullptr, frame.rgba.data(), frame.width * 4, 0);
  back.Reset();
  hr = fail_at_ == kPresent ? E_FAIL : stage.chain->Present(1, 0);
  if (FAILED(hr)) { Fail(stage, kPresent, hr); return false; }
  stage.may = false;
  if (stage.source && stage.source->shown) stage.source->shown(Ms(began));
  { std::lock_guard<std::mutex> lock(mutex_); ++stats_.frames; }
  return true;
}

bool DirectPicture::DrawHandle(Stage& stage, const Image& image) {
  if (image.rgba.empty() || !image.width || !image.height || image.rgba.size() != size_t(image.width) * image.height * 4) {
    return SUCCEEDED(stage.grip->SetContent(nullptr));
  }
  if (!stage.handle || stage.handleWidth != image.width || stage.handleHeight != image.height) {
    stage.handle.Reset();
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = image.width; desc.Height = image.height; desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; desc.BufferCount = 2; desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.Scaling = DXGI_SCALING_STRETCH; desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    ComPtr<IDXGISwapChain1> chain;
    if (fail_at_ == kHandle || FAILED(stage.factory->CreateSwapChainForComposition(stage.device.Get(), &desc, nullptr, &chain)) || FAILED(chain.As(&stage.handle))) return false;
    stage.handleWidth = image.width; stage.handleHeight = image.height;
  }
  ComPtr<ID3D11Texture2D> back;
  if (FAILED(stage.handle->GetBuffer(0, IID_PPV_ARGS(&back)))) return false;
  stage.context->UpdateSubresource(back.Get(), 0, nullptr, image.rgba.data(), image.width * 4, 0);
  back.Reset();
  return SUCCEEDED(stage.handle->Present(0, 0)) && SUCCEEDED(stage.grip->SetContent(stage.handle.Get())) &&
      SUCCEEDED(stage.grip->SetOffsetX(float(image.left))) && SUCCEEDED(stage.grip->SetOffsetY(float(image.top)));
}

// Everything is made ready while Flutter still shows the stream. Only then the pictures come here, the newest first, and
// the layer with it goes up: nothing older is ever seen, and none that came meanwhile is lost. False: not now.
bool DirectPicture::Enter(Stage& stage, const Want& want) {
  const auto began = Clock::now();
  stage.change = want.change;
  const auto usable = [&](const std::shared_ptr<DecodedFrame>& f) {
    return f && f->width == want.width && f->height == want.height && (f->gpu ? f->gpu->owner && f->gpu->texture : f->rgba.size() == size_t(f->width) * f->height * 4);
  };
  std::shared_ptr<gpu::Device> owner;
  { const auto newest = want.source->look(); if (!usable(newest)) return false; if (newest->gpu) owner = newest->gpu->owner; }
  const bool gpu = owner != nullptr;
  // The stream's card is gone, and the stream does not know yet: the pictures after it come from another device.
  if (gpu && FAILED(Gone(owner->device.Get()))) return false;
  if (!stage.device || stage.shared != owner || FAILED(Gone(stage.device.Get()))) {
    stage.Drop();
    HRESULT hr = fail_at_ == kDevice ? E_FAIL : S_OK;
    if (SUCCEEDED(hr) && gpu) { stage.shared = owner; stage.device = stage.shared->device; stage.context = stage.shared->context; }
    else if (SUCCEEDED(hr)) {
      if (at_) at_(kDevice);
      const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
      const auto adapter = want.source->adapter;
      const auto type = warp_ ? D3D_DRIVER_TYPE_WARP : adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE;
      hr = D3D11CreateDevice(warp_ ? nullptr : adapter.Get(), type, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &stage.device, nullptr, &stage.context);
    }
    ComPtr<IDXGIDevice> dxgi; ComPtr<IDXGIAdapter> adapter;
    if (SUCCEEDED(hr)) hr = stage.device.As(&dxgi);
    if (SUCCEEDED(hr)) hr = dxgi->GetAdapter(&adapter);
    if (SUCCEEDED(hr)) hr = adapter->GetParent(IID_PPV_ARGS(&stage.factory));
    if (FAILED(hr)) { Fail(stage, kDevice, hr); return false; }
    stage.format = gpu ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
  }
  if (!stage.chain || stage.width != want.width || stage.height != want.height) {
    stage.DropChain();
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = want.width; desc.Height = want.height; desc.Format = stage.format; desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; desc.BufferCount = 2; desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.Scaling = DXGI_SCALING_STRETCH; desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE; desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    ComPtr<IDXGISwapChain1> chain;
    HRESULT hr = fail_at_ == kSwapChain ? E_FAIL : stage.factory->CreateSwapChainForComposition(stage.device.Get(), &desc, nullptr, &chain);
    if (SUCCEEDED(hr)) hr = chain.As(&stage.chain);
    // One picture on its way at most: the next is taken when this one is on the screen.
    if (SUCCEEDED(hr)) hr = stage.chain->SetMaximumFrameLatency(1);
    if (SUCCEEDED(hr) && !(stage.ready = stage.chain->GetFrameLatencyWaitableObject())) hr = E_FAIL;
    if (FAILED(hr)) { Fail(stage, kSwapChain, hr); return false; }
    stage.width = want.width; stage.height = want.height;
  }
  if (!stage.target || stage.top != want.top) {
    stage.root.Reset(); stage.picture.Reset(); stage.grip.Reset(); stage.target.Reset(); stage.composition.Reset();
    ComPtr<IDXGIDevice> dxgi;
    HRESULT hr = fail_at_ == kTarget ? E_FAIL : stage.device.As(&dxgi);
    if (SUCCEEDED(hr)) hr = DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&stage.composition));
    if (SUCCEEDED(hr)) hr = stage.composition->CreateTargetForHwnd(want.top, TRUE, &stage.target);
    if (SUCCEEDED(hr)) hr = stage.composition->CreateVisual(&stage.root);
    if (SUCCEEDED(hr)) hr = stage.composition->CreateVisual(&stage.picture);
    if (SUCCEEDED(hr)) hr = stage.composition->CreateVisual(&stage.grip);
    if (SUCCEEDED(hr)) hr = stage.root->AddVisual(stage.picture.Get(), FALSE, nullptr);
    if (SUCCEEDED(hr)) hr = stage.root->AddVisual(stage.grip.Get(), TRUE, stage.picture.Get());
    if (FAILED(hr)) { Fail(stage, kTarget, hr); return false; }
    stage.top = want.top;
  }
  HRESULT hr = fail_at_ == kVisual ? E_FAIL : stage.picture->SetContent(stage.chain.Get());
  if (SUCCEEDED(hr)) hr = stage.root->SetOffsetX(float(want.at.x));
  if (SUCCEEDED(hr)) hr = stage.root->SetOffsetY(float(want.at.y));
  std::shared_ptr<Image> handle; uint64_t handleChange = 0;
  { std::lock_guard<std::mutex> lock(mutex_); handle = handle_; handleChange = handle_change_; }
  if (SUCCEEDED(hr) && handle && !DrawHandle(stage, *handle)) { Fail(stage, kHandle, E_FAIL); return false; }
  stage.handleChange = handleChange;
  if (!stage.may && WaitForSingleObject(stage.ready, 100) != WAIT_OBJECT_0) return false;
  stage.may = true;
  const auto current = [&] { std::lock_guard<std::mutex> lock(mutex_); return !stop_ && want_.on && want_.change == want.change; };
  if (at_) at_(kPresent);
  if (!current()) return false;
  // From here on Flutter takes none, so what comes now is shown after this one.
  stage.source = want.source;
  want.source->route(wake_);
  const auto frame = want.source->take(true);
  if (!usable(frame) || (frame->gpu ? frame->gpu->owner : nullptr) != owner) { HandOver(stage); return false; }
  if (SUCCEEDED(hr) && !Picture(stage, *frame)) return false;
  if (at_) at_(kVisual);
  // Covered meanwhile: a layer that goes up now would hide what covers it.
  bool covered = false;
  { std::lock_guard<std::mutex> lock(mutex_); covered = stop_ || !want_.on || want_.change != want.change; up_ = !covered; }
  if (covered) { HandOver(stage); return false; }
  if (SUCCEEDED(hr)) hr = stage.target->SetRoot(stage.root.Get());
  if (SUCCEEDED(hr)) hr = stage.composition->Commit();
  if (FAILED(hr)) { Fail(stage, kVisual, hr); return false; }
  stage.up = true;
  showing_ = true;
  std::lock_guard<std::mutex> lock(mutex_);
  ++stats_.entered; stats_.enterMs = Ms(began); stats_.failure = S_OK; stats_.step = kNone;
  return true;
}

void DirectPicture::Run() noexcept {
  const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
  Stage stage;
  const auto lost = [&] { if (const HRESULT why = Gone(stage.device.Get()); FAILED(why)) Fail(stage, kLost, why); };
  try {
    for (;;) {
      Want want; std::shared_ptr<Image> handle; uint64_t handleChange = 0;
      { std::lock_guard<std::mutex> lock(mutex_); if (stop_) break; want = want_; handle = handle_; handleChange = handle_change_; }
      if (!want.on) {
        if (stage.source) {
          HandOver(stage);
          // (The stream's own device goes with its stream: a card that was reset is not kept alive from here.)
          if (stage.shared) stage.Drop(); else stage.DropChain();
          continue;
        }
        if (stage.shared) stage.Drop();
        WaitForSingleObject(wake_, INFINITE); continue;
      }
      if (!stage.source || stage.change != want.change) {
        // Another place, size or stream: Flutter in between.
        if (stage.source) { HandOver(stage); continue; }
        if (!Enter(stage, want)) WaitForSingleObject(wake_, 50);
        continue;
      }
      if (handle && stage.handleChange != handleChange) {
        stage.handleChange = handleChange;
        if (!DrawHandle(stage, *handle) || FAILED(stage.composition->Commit())) { Fail(stage, kHandle, E_FAIL); continue; }
      }
      if (!stage.may) {
        const HANDLE either[] = {stage.ready, wake_};
        // (A screen that is off asks for no pictures.)
        if (WaitForMultipleObjects(2, either, FALSE, kLook) == WAIT_OBJECT_0) stage.may = true; else lost();
        continue;
      }
      const auto frame = stage.source->take(false);
      if (!frame) { if (WaitForSingleObject(wake_, kLook) == WAIT_TIMEOUT) lost(); continue; }
      if (frame->width != stage.width || frame->height != stage.height || (frame->gpu ? stage.shared != frame->gpu->owner : stage.shared != nullptr)) {
        // Not a picture for this place: Flutter shows it (it is the newest), until one fits again (Enter).
        HandOver(stage);
        continue;
      }
      Picture(stage, *frame);
    }
  } catch (...) {
    std::lock_guard<std::mutex> lock(mutex_); stats_.failure = E_FAIL; over_ = true; want_.on = false;
  }
  if (stage.source) { stage.source->route(nullptr); stage.source.reset(); }
  showing_ = false;
  stage.Drop();
  { std::lock_guard<std::mutex> lock(mutex_); up_ = false; }
  if (com) CoUninitialize();
}
}  // namespace multitap
