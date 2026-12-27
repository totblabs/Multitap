// GPU presentation plumbing on the WARP software rasterizer: the D3D11 video
// processor NV12 -> BGRA conversion against the CPU reference, the pooled
// shared textures (opened by a second device the way Flutter's renderer opens
// them), scaling, the lossless overlay copy, moves on the overlay, the waits for the GPU, a card
// that goes away and the adapter selection fallbacks. WARP stands in for a GPU; it proves the plumbing and the colour
// maths, not a real GPU's speed or driver behaviour.
#include "gpu_video.h"
#include "gpu_lossless.h"
#include "losable_card.h"
#include "../../../../native/windows_video/color.hpp"
#include <intrin.h>
#include <cmath>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>

using namespace multitap;
namespace {
unsigned checks = 0;
void require(bool ok, const char* reason) { ++checks; if (!ok) throw std::runtime_error(reason); }

// Smooth gradients plus flat blocks. Chroma is constant over every 2x2 block,
// as in decoded video; the maths below compares like with like.
std::vector<uint8_t> makeNv12(uint32_t width, uint32_t height, bool full_range, uint32_t seed) {
  std::mt19937 random(seed);
  std::vector<uint8_t> data(size_t(width) * height * 3 / 2);
  const int low = full_range ? 0 : 16, high = full_range ? 255 : 235;
  for (uint32_t y = 0; y < height; ++y) for (uint32_t x = 0; x < width; ++x) data[size_t(y) * width + x] = uint8_t(low + (high - low) * ((x + y) % 64) / 63);
  uint8_t* uv = data.data() + size_t(width) * height;
  for (uint32_t y = 0; y < height / 2; ++y) for (uint32_t x = 0; x < width / 2; ++x) {
    const bool flat = (x / 8 + y / 8) % 2 == 0;
    uv[size_t(y) * width + x * 2] = uint8_t(flat ? 128 + int(random() % 3) - 1 : 128 + int((x * 3) % 60) - 30);
    uv[size_t(y) * width + x * 2 + 1] = uint8_t(flat ? 128 + int(random() % 3) - 1 : 128 + int((y * 3) % 60) - 30);
  }
  return data;
}
struct Diff { int max = 0; double mean = 0; };
Diff compare(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, uint32_t width, uint32_t height, uint32_t margin) {
  Diff d; double sum = 0; size_t n = 0;
  for (uint32_t y = margin; y + margin < height; ++y) for (uint32_t x = margin; x + margin < width; ++x) for (int c = 0; c < 3; ++c) {
    const int delta = std::abs(int(a[(size_t(y) * width + x) * 4 + c]) - int(b[(size_t(y) * width + x) * 4 + c]));
    d.max = std::max(d.max, delta); sum += delta; ++n;
  }
  d.mean = n ? sum / double(n) : 0; return d;
}

std::string conversion(const std::shared_ptr<gpu::Device>& device) {
  constexpr uint32_t width = 160, height = 96;
  gpu::Converter converter(device);
  std::string out;
  int worst = 0;
  for (const bool bt709 : {false, true}) for (const bool full : {false, true}) {
    const auto nv12 = makeNv12(width, height, full, bt709 ? 1 : 2);
    std::vector<uint8_t> reference(size_t(width) * height * 4);
    video::nv12ToRgba(nv12.data(), reference.data(), width, height, width, height, bt709, full);
    std::shared_ptr<gpu::Frame> frame;
    const HRESULT hr = converter.FromSystem(nv12.data(), width, height, width, height, width, height, gpu::Colour{bt709, full}, frame);
    require(SUCCEEDED(hr) && frame, "NV12 system memory conversion failed");
    std::vector<uint8_t> gpuRgba;
    require(frame->ReadRgba(gpuRgba), "Readback failed");
    for (size_t i = 3; i < gpuRgba.size(); i += 4) if (gpuRgba[i] != 255) throw std::runtime_error("Output alpha is not opaque");
    const auto d = compare(reference, gpuRgba, width, height, 0);
    worst = std::max(worst, d.max);
    out += std::string(bt709 ? "709" : "601") + (full ? "F" : "L") + ":max" + std::to_string(d.max) + "/mean" + std::to_string(d.mean).substr(0, 5) + " ";
    require(d.max == 0, "GPU conversion is not pixel-exact against the CPU reference");
  }
  // Cropped visible area: the coded height is larger than the picture.
  {
    constexpr uint32_t codedHeight = 112;
    auto nv12 = makeNv12(width, codedHeight, false, 9);
    std::vector<uint8_t> reference(size_t(width) * height * 4);
    video::nv12ToRgba(nv12.data(), reference.data(), width, height, width, codedHeight, false, false);
    std::shared_ptr<gpu::Frame> frame;
    require(SUCCEEDED(converter.FromSystem(nv12.data(), width, codedHeight, width, height, width, height, gpu::Colour{}, frame)), "Cropped conversion failed");
    std::vector<uint8_t> gpuRgba; require(frame->ReadRgba(gpuRgba) && frame->width == width && frame->height == height, "Cropped frame size");
    require(compare(reference, gpuRgba, width, height, 0).max == 0, "Cropped conversion differs from the CPU reference");
  }
  return "{\"case\":\"conversion\",\"worstChannelError\":" + std::to_string(worst) + ",\"detail\":\"" + out + "\"}";
}

std::string sharing(const std::shared_ptr<gpu::Device>& device) {
  // The reader is another device on the same adapter, like Flutter's ANGLE.
  Microsoft::WRL::ComPtr<ID3D11Device> reader; Microsoft::WRL::ComPtr<ID3D11DeviceContext> readerContext;
  require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &reader, nullptr, &readerContext)), "Second device");
  constexpr uint32_t width = 64, height = 64;
  gpu::Converter converter(device);
  std::vector<std::shared_ptr<gpu::Frame>> held;
  const auto nv12 = makeNv12(width, height, false, 3);
  std::vector<uint8_t> reference(size_t(width) * height * 4);
  video::nv12ToRgba(nv12.data(), reference.data(), width, height, width, height, false, false);
  for (size_t i = 0; i < gpu::Pool::kMaximum; ++i) {
    std::shared_ptr<gpu::Frame> frame;
    require(SUCCEEDED(converter.FromSystem(nv12.data(), width, height, width, height, width, height, gpu::Colour{}, frame)), "Pooled conversion");
    require(frame->shared != nullptr, "No shared handle");
    held.push_back(frame);
  }
  std::shared_ptr<gpu::Frame> none;
  const HRESULT exhausted = converter.FromSystem(nv12.data(), width, height, width, height, width, height, gpu::Colour{}, none);
  require(exhausted == E_PENDING && !none, "An exhausted pool did not drop the frame");
  // Open the last frame's handle on the reader and read it back.
  Microsoft::WRL::ComPtr<ID3D11Texture2D> opened;
  require(SUCCEEDED(reader->OpenSharedResource(held.back()->shared, IID_PPV_ARGS(&opened))), "Flutter-style device cannot open the shared handle");
  D3D11_TEXTURE2D_DESC desc{}; opened->GetDesc(&desc);
  require(desc.Width == width && desc.Height == height && desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM, "Shared texture description");
  desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0; desc.MiscFlags = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> staging; require(SUCCEEDED(reader->CreateTexture2D(&desc, nullptr, &staging)), "Staging");
  readerContext->CopyResource(staging.Get(), opened.Get());
  D3D11_MAPPED_SUBRESOURCE map{}; require(SUCCEEDED(readerContext->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map)), "Map");
  std::vector<uint8_t> rgba(size_t(width) * height * 4);
  for (uint32_t y = 0; y < height; ++y) for (uint32_t x = 0; x < width; ++x) {
    const uint8_t* p = static_cast<const uint8_t*>(map.pData) + size_t(y) * map.RowPitch + x * 4; uint8_t* t = &rgba[(size_t(y) * width + x) * 4];
    t[0] = p[2]; t[1] = p[1]; t[2] = p[0]; t[3] = p[3];
  }
  readerContext->Unmap(staging.Get(), 0);
  require(compare(reference, rgba, width, height, 0).max == 0, "The other device does not see the converted picture");
  // Releasing returns a texture to the pool (first released, first reused).
  const HANDLE firstHandle = held.front()->shared;
  held.front().reset();
  std::shared_ptr<gpu::Frame> again;
  require(SUCCEEDED(converter.FromSystem(nv12.data(), width, height, width, height, width, height, gpu::Colour{}, again)) && again->shared == firstHandle, "A released texture was not reused");
  return "{\"case\":\"sharing\",\"pool\":" + std::to_string(gpu::Pool::kMaximum) + ",\"openedByOtherDevice\":true}";
}

// An NV12 texture as a hardware decoder delivers it (plane views sampled by the
// converter), when the adapter can create one; WARP may not.
std::string textureInput(const std::shared_ptr<gpu::Device>& device) {
  constexpr uint32_t width = 96, height = 64;
  const auto nv12 = makeNv12(width, height, false, 11);
  std::vector<uint8_t> reference(size_t(width) * height * 4);
  video::nv12ToRgba(nv12.data(), reference.data(), width, height, width, height, false, false);
  gpu::Converter converter(device);
  int checked = 0;
  std::string notes;
  for (const UINT arraySize : {1u, 3u}) for (const UINT bind : {UINT(D3D11_BIND_SHADER_RESOURCE), UINT(0)}) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width; desc.Height = height; desc.MipLevels = 1; desc.ArraySize = arraySize; desc.Format = DXGI_FORMAT_NV12;
    desc.SampleDesc.Count = 1; desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = bind;
    std::vector<D3D11_SUBRESOURCE_DATA> data(arraySize, D3D11_SUBRESOURCE_DATA{nv12.data(), width, width * height});
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    if (FAILED(device->device->CreateTexture2D(&desc, data.data(), &texture))) { notes += "create-failed(bind=" + std::to_string(bind) + ",n=" + std::to_string(arraySize) + ") "; continue; }
    std::shared_ptr<gpu::Frame> frame;
    const HRESULT hr = converter.FromTexture(texture.Get(), arraySize - 1, width, height, width, height, gpu::Colour{}, frame);
    if (FAILED(hr)) { notes += "convert-failed(bind=" + std::to_string(bind) + ",n=" + std::to_string(arraySize) + ",hr=" + std::to_string(hr) + ") "; continue; }  // the driver cannot sample this layout: the real path then falls back to the CPU
    std::vector<uint8_t> rgba; require(frame->ReadRgba(rgba), "Readback");
    require(compare(reference, rgba, width, height, 0).max == 0, "An NV12 texture converts differently from the CPU reference");
    ++checked;
  }
  return "{\"case\":\"textureInput\",\"layoutsConverted\":" + std::to_string(checked) + ",\"notes\":\"" + notes + "\"}";
}
std::string scalingAndOverlay(const std::shared_ptr<gpu::Device>& device) {
  gpu::Converter scaler(device);
  constexpr uint32_t sw = 64, sh = 64, lw = 128, lh = 128;
  std::vector<uint8_t> nv12(size_t(sw) * sh * 3 / 2);
  std::fill(nv12.begin(), nv12.begin() + sw * sh, uint8_t(126)); std::fill(nv12.begin() + sw * sh, nv12.end(), uint8_t(128));  // flat grey
  std::shared_ptr<gpu::Frame> video;
  require(SUCCEEDED(scaler.FromSystem(nv12.data(), sw, sh, sw, sh, sw, sh, gpu::Colour{}, video)), "Video-size frame");
  std::shared_ptr<gpu::Frame> scaled;
  require(SUCCEEDED(scaler.Scale(*video, lw, lh, scaled)) && scaled->width == lw && scaled->height == lh, "Scaled frame");
  std::vector<uint8_t> up; require(scaled->ReadRgba(up), "Scaled readback");
  require(std::abs(int(up[(64 * lw + 64) * 4]) - 128) <= 3 && std::abs(int(up[(5 * lw + 5) * 4 + 1]) - 128) <= 3, "A flat picture changed in scaling");
  // Overlay: two random 64x64 tiles copied over the scaled picture.
  gpu::Overlay overlay(device);
  require(SUCCEEDED(overlay.Configure(lw, lh)), "Overlay");
  std::mt19937 random(5);
  std::vector<uint8_t> layer(size_t(lw) * lh * 4);
  for (auto& b : layer) b = uint8_t(random());
  for (size_t i = 3; i < layer.size(); i += 4) layer[i] = 255;
  for (uint32_t ty = 0; ty < 2; ++ty) for (uint32_t tx = 0; tx < 2; ++tx) overlay.UploadTile(tx * 64, ty * 64, 64, 64, layer.data() + (size_t(ty) * 64 * lw + tx * 64) * 4, size_t(lw) * 4);
  overlay.CopyRun(*scaled, 64, 0, 64, 64);   // top-right tile
  overlay.CopyRun(*scaled, 0, 64, 128, 64);  // the whole bottom row as one run
  require(SUCCEEDED(scaler.Finish()), "Finish");
  require(scaled->ReadRgba(up), "Overlay readback");
  for (uint32_t y = 0; y < lh; ++y) for (uint32_t x = 0; x < lw; ++x) {
    const bool tile = (y < 64 && x >= 64) || y >= 64;
    for (int c = 0; c < 4; ++c) {
      const uint8_t got = up[(size_t(y) * lw + x) * 4 + c];
      if (tile) { if (got != layer[(size_t(y) * lw + x) * 4 + c]) throw std::runtime_error("A copied lossless tile is not pixel exact"); }
      else if (c < 3 && std::abs(int(got) - 128) > 3) throw std::runtime_error("A pixel outside the tiles changed");
    }
  }
  ++checks;
  // Clone keeps the pixels.
  std::shared_ptr<gpu::Frame> copy; gpu::Converter cloner(device);
  require(SUCCEEDED(cloner.Clone(*scaled, copy)), "Clone");
  std::vector<uint8_t> clone; require(copy->ReadRgba(clone) && clone == up, "Cloned frame differs");
  return "{\"case\":\"scalingAndOverlay\",\"tilesExact\":true}";
}

// tiles-v2 on the GPU path: after a move with its rectangles, and a tile that
// came back behind them, the frame the overlay gives equals the CPU
// compositor's, pixel for pixel, on the frame they belong to and not before.
std::string movesOnOverlay(const std::shared_ptr<gpu::Device>& device) {
  constexpr uint32_t w = 256, h = 192;  // 4 x 3 tiles
  constexpr int paneX = 30, paneY = 20, paneW = 196, paneH = 150, dy = 17;
  const auto mix = [](uint32_t a, uint32_t b) { uint32_t v = a * 0x9e3779b1u ^ (b + 0x85ebca6bu); v ^= v >> 15; v *= 0x2c1b3c6du; v ^= v >> 12; return v; };
  const auto desktop = [&](int offset, uint32_t stamp) {  // BGRA: chrome, a pane showing document rows from `offset`
    std::vector<uint8_t> bgra(size_t(w) * h * 4);
    for (int y = 0; y < int(h); ++y) for (int x = 0; x < int(w); ++x) {
      const bool inside = x >= paneX && x < paneX + paneW && y >= paneY && y < paneY + paneH;
      uint32_t colour = inside ? mix(uint32_t(x), uint32_t(y - paneY + offset)) : mix(uint32_t(x) + 7777u, uint32_t(y));
      if (stamp && x >= 232 && x < 248 && y >= 4 && y < 12) colour = stamp;  // a change in the chrome (tile 3)
      uint8_t* p = &bgra[(size_t(y) * w + size_t(x)) * 4]; p[0] = uint8_t(colour); p[1] = uint8_t(colour >> 8); p[2] = uint8_t(colour >> 16); p[3] = 255;
    }
    return bgra;
  };
  const auto rgbaOf = [](std::vector<uint8_t> pixels) { for (size_t n = 0; n < pixels.size(); n += 4) std::swap(pixels[n], pixels[n + 2]); return pixels; };
  const auto before = desktop(500, 0), after = desktop(500 + dy, 0xff00ff00u);
  gpu::Converter converter(device); gpu::Overlay overlay(device);
  lossless::Compositor onGpu, onCpu;
  require(onGpu.Configure(w, h) && onCpu.Configure(w, h), "Compositors");
  uint32_t sequence = 0;
  const auto offer = [&](std::vector<uint8_t> bytes) {
    const size_t had = onGpu.addedTiles().size();
    require(onGpu.Accept(bytes.data(), bytes.size()) == lossless::Compositor::Outcome::accepted && onCpu.Accept(bytes.data(), bytes.size()) == lossless::Compositor::Outcome::accepted, "Tile packet");
    require(gpu::UploadAddedTiles(onGpu, overlay, had), "Overlay upload");
  };
  {
    lossless::PayloadBuilder builder(w, h, ++sequence, lossless::noDrop, {});
    for (uint32_t i = 0; i < 12; ++i) { const auto r = lossless::tileRect(i, w, h); builder.add(uint16_t(i), &before[(size_t(r.y) * w + r.x) * 4], size_t(w) * 4); }
    offer(builder.finish());
  }
  std::vector<uint8_t> nv12(size_t(w) * h * 3 / 2, uint8_t(128));
  // One decoded frame through both paths; the CPU path starts from the same converted video pixels.
  const auto frameAt = [&](uint64_t pts, std::vector<uint8_t>& cpu) {
    std::shared_ptr<gpu::Frame> plain, video;
    require(SUCCEEDED(converter.FromSystem(nv12.data(), w, h, w, h, w, h, gpu::Colour{}, plain)) && plain->ReadRgba(cpu), "Video frame");
    onCpu.ComposeDecoded(cpu.data(), size_t(w) * 4, pts);
    // As the engine: the conversion is only submitted, and the tiles go over it before anybody waited.
    converter.set_deferred(true); const bool fences = converter.deferred(); const uint64_t waited = converter.waits();
    require(SUCCEEDED(converter.FromSystem(nv12.data(), w, h, w, h, w, h, gpu::Colour{}, video)), "Submitted video frame");
    DecodedFrame frame; frame.width = w; frame.height = h; frame.pts_us = pts; frame.gpu = video; frame.gpu_ticket = converter.TakeTicket();
    converter.set_deferred(false);
    require(!fences || frame.gpu_ticket, "The conversion was not submitted");
    const bool tiles = onGpu.presentTiles() > 0;
    require(SUCCEEDED(gpu::ComposeDecoded(onGpu, converter, overlay, frame)), "GPU composition");
    require(!frame.gpu_ticket && (!fences || !tiles || converter.waits() == waited + 1), "A picture with tiles waited for the GPU more than once");
    std::vector<uint8_t> got; require(frame.gpu->ReadRgba(got), "Readback");
    return got;
  };
  std::vector<uint8_t> cpu;
  require(frameAt(10, cpu) == cpu && cpu == rgbaOf(before), "The settled desktop is not exact on the GPU path");
  {
    // The scroll, due with frame 20: tile 3 dropped, the move, its strip, tile 3 back with its change.
    lossless::PayloadBuilder builder(w, h, ++sequence, 20, {3});
    builder.move(uint16_t(paneX), uint16_t(paneY), uint16_t(paneW), uint16_t(paneH), int16_t(dy));
    for (int x = paneX; x < paneX + paneW; x += 64) {
      const int width = std::min(64, paneX + paneW - x), top = paneY + paneH - dy;
      builder.rect(uint16_t(x), uint16_t(top), uint16_t(width), uint16_t(dy), &after[(size_t(top) * w + size_t(x)) * 4], size_t(w) * 4);
    }
    const auto r = lossless::tileRect(3, w, h);
    builder.add(3, &after[(size_t(r.y) * w + r.x) * 4], size_t(w) * 4);
    offer(builder.finish());
  }
  require(frameAt(19, cpu) == cpu && cpu == rgbaOf(before), "A move showed before its frame on the GPU path");
  require(frameAt(20, cpu) == cpu && cpu == rgbaOf(after), "The scrolled pane is not exact on the GPU path");
  // New tiles over the picture that is shown: a copy with them on it, finished once.
  {
    std::shared_ptr<gpu::Frame> video; require(SUCCEEDED(converter.FromSystem(nv12.data(), w, h, w, h, w, h, gpu::Colour{}, video)), "Shown frame");
    DecodedFrame shown, next; shown.width = w; shown.height = h; shown.pts_us = 20; shown.gpu = video;
    require(SUCCEEDED(gpu::ComposeDecoded(onGpu, converter, overlay, shown)), "Shown frame with tiles");
    const auto stripe = desktop(500 + dy, 0xff0000ffu); const auto r = lossless::tileRect(3, w, h);
    lossless::PayloadBuilder builder(w, h, ++sequence, lossless::noDrop, {}); builder.add(3, &stripe[(size_t(r.y) * w + r.x) * 4], size_t(w) * 4); offer(builder.finish());
    const uint64_t waited = converter.waits();
    require(gpu::RepublishLatest(onGpu, converter, overlay, &shown, next) && next.gpu && next.gpu != shown.gpu && next.pts_us == 20, "Republished picture");
    require(converter.waits() == waited + 1, "A republished picture waited for the GPU more than once");
    std::vector<uint8_t> got; require(next.gpu->ReadRgba(got) && got == rgbaOf(stripe), "The republished picture is not exact");
    lossless::PayloadBuilder back(w, h, ++sequence, lossless::noDrop, {}); back.add(3, &after[(size_t(r.y) * w + r.x) * 4], size_t(w) * 4); offer(back.finish());
  }
  require(frameAt(21, cpu) == cpu && cpu == rgbaOf(after) && !onGpu.poisoned() && onGpu.stats().moves == 1 && onGpu.movedTiles().empty(), "The scrolled pane did not stay exact on the GPU path");
  return "{\"case\":\"movesOnOverlay\",\"exactOnItsFrame\":true}";
}

// tiles-resync-v1 on the GPU path: a restarted source's packet 1 arrives while
// the old source's adds still wait for a picture (a longer added list than the
// new one). Its tiles must reach the overlay, never the old pixels.
std::string restartOnOverlay(const std::shared_ptr<gpu::Device>& device) {
  constexpr uint32_t w = 256, h = 192;  // 4 x 3 tiles
  const auto picture = [&](uint8_t seed) {
    std::vector<uint8_t> bgra(size_t(w) * h * 4);
    for (size_t n = 0; n < bgra.size(); n += 4) { bgra[n] = uint8_t(seed + n / 4 * 3); bgra[n + 1] = uint8_t(seed * 7 + n / 4 / w); bgra[n + 2] = uint8_t(255 - seed); bgra[n + 3] = 255; }
    return bgra;
  };
  const auto old = picture(10), fresh = picture(200);
  const auto packet = [&](const std::vector<uint8_t>& from, uint32_t sequence, uint32_t tiles) {
    lossless::PayloadBuilder builder(w, h, sequence, lossless::noDrop, {});
    for (uint32_t i = 0; i < tiles; ++i) { const auto r = lossless::tileRect(i, w, h); builder.add(uint16_t(i), &from[(size_t(r.y) * w + r.x) * 4], size_t(w) * 4); }
    return builder.finish();
  };
  gpu::Converter converter(device); gpu::Overlay overlay(device);
  lossless::Compositor compositor; require(compositor.Configure(w, h), "Compositor");
  const auto first = packet(old, 1, 12), second = packet(old, 2, 12), restart = packet(fresh, 1, 3);
  require(gpu::AcceptTiles(compositor, &overlay, first.data(), first.size()) && gpu::AcceptTiles(compositor, &overlay, second.data(), second.size()), "Old source's packets");
  require(compositor.addedTiles().size() == 24 && !compositor.stats().restarts, "Fixture: the old adds do not wait");
  require(gpu::AcceptTiles(compositor, &overlay, restart.data(), restart.size()), "Restarted source's packet 1");
  require(compositor.stats().restarts == 1 && compositor.presentTiles() == 3 && compositor.addedTiles().size() == 3 && !compositor.poisoned(), "The compositor did not start over");
  std::vector<uint8_t> nv12(size_t(w) * h * 3 / 2, uint8_t(128));
  std::shared_ptr<gpu::Frame> video; std::vector<uint8_t> plain;
  require(SUCCEEDED(converter.FromSystem(nv12.data(), w, h, w, h, w, h, gpu::Colour{}, video)) && video->ReadRgba(plain), "Video frame");
  DecodedFrame frame; frame.width = w; frame.height = h; frame.pts_us = 10; frame.gpu = video;
  require(SUCCEEDED(gpu::ComposeDecoded(compositor, converter, overlay, frame)), "GPU composition");
  std::vector<uint8_t> got; require(frame.gpu->ReadRgba(got), "Readback");
  for (uint32_t i = 0; i < 12; ++i) {
    const auto r = lossless::tileRect(i, w, h);
    for (uint32_t y = r.y; y < r.y + r.height; ++y) for (uint32_t x = r.x; x < r.x + r.width; ++x) {
      const size_t at = (size_t(y) * w + x) * 4;
      if (i < 3) require(got[at] == fresh[at + 2] && got[at + 1] == fresh[at + 1] && got[at + 2] == fresh[at], "A restarted tile showed other pixels than its own");
      else require(got[at] == plain[at] && got[at + 1] == plain[at + 1] && got[at + 2] == plain[at + 2], "A tile of the old source survived the restart");
    }
  }
  return "{\"case\":\"restartOnOverlay\",\"pendingAddsBefore\":24,\"exact\":true}";
}

// The two waits for the GPU (Wait for a ticket, Finish for everything) leave the processor to the others: both used to
// ask again and again until the work was done, some milliseconds of a whole processor for every picture with a tile on
// it. Neither may return early: another device reads the picture right after it (Flutter's, without a lock).
std::string waiting(const std::shared_ptr<gpu::Device>& device) {
  constexpr uint32_t w = 1280, h = 720, lw = 2560, lh = 1440;
  Microsoft::WRL::ComPtr<ID3D11Device> reader; Microsoft::WRL::ComPtr<ID3D11DeviceContext> readerContext;
  require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &reader, nullptr, &readerContext)), "Second device");
  const auto seen = [&](const gpu::Frame& frame) {  // one pixel near the last corner, as the other device finds it now
    Microsoft::WRL::ComPtr<ID3D11Texture2D> opened, staging;
    require(SUCCEEDED(reader->OpenSharedResource(frame.shared, IID_PPV_ARGS(&opened))), "The other device cannot open the picture");
    D3D11_TEXTURE2D_DESC desc{}; opened->GetDesc(&desc);
    desc.Width = desc.Height = 1; desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0; desc.MiscFlags = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    require(SUCCEEDED(reader->CreateTexture2D(&desc, nullptr, &staging)), "Staging");
    const D3D11_BOX box{frame.width - 9, frame.height - 9, 0, frame.width - 8, frame.height - 8, 1};
    readerContext->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, opened.Get(), 0, &box);
    D3D11_MAPPED_SUBRESOURCE map{}; require(SUCCEEDED(readerContext->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map)), "Map");
    const int grey = static_cast<const uint8_t*>(map.pData)[1]; readerContext->Unmap(staging.Get(), 0); return grey;
  };
  gpu::Converter converter(device);
  std::shared_ptr<gpu::Frame> dark, light;
  std::vector<uint8_t> nv12(size_t(w) * h * 3 / 2, uint8_t(128));
  std::fill(nv12.begin(), nv12.begin() + size_t(w) * h, uint8_t(40));
  require(SUCCEEDED(converter.FromSystem(nv12.data(), w, h, w, h, w, h, gpu::Colour{}, dark)), "Dark picture");
  std::fill(nv12.begin(), nv12.begin() + size_t(w) * h, uint8_t(200));
  require(SUCCEEDED(converter.FromSystem(nv12.data(), w, h, w, h, w, h, gpu::Colour{}, light)), "Light picture");
  converter.set_deferred(true);
  if (!converter.deferred()) return "{\"case\":\"waiting\",\"skipped\":\"no fences\"}";
  std::string out;
  for (const bool ticket : {true, false}) {
    // Work for some hundredths of a second into one texture, the light picture last.
    std::shared_ptr<gpu::Frame> large, last;
    for (int i = 0; i < 40; ++i) { large.reset(); require(SUCCEEDED(converter.Scale(i % 2 ? *light : *dark, lw, lh, large, false)), "Scaling"); }
    require(SUCCEEDED(converter.FromSystem(nv12.data(), w, h, w, h, w, h, gpu::Colour{}, last)), "Last picture");
    const uint64_t number = converter.TakeTicket();
    require(number && !converter.Completed(number), "Fixture: nothing left to wait for");
    ULONG64 before = 0, after = 0; const bool counted = QueryThreadCycleTime(GetCurrentThread(), &before);
    const uint64_t clock = __rdtsc(); const auto began = std::chrono::steady_clock::now();
    const HRESULT waited = ticket ? converter.Wait(number) : converter.Finish();
    const uint64_t passed = __rdtsc() - clock; const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
    require(counted && QueryThreadCycleTime(GetCurrentThread(), &after) && passed, "Thread time");
    require(SUCCEEDED(waited) && converter.Completed(number), "The wait ended before the GPU did");
    const int grey = seen(*large); require(grey > 200, "The other device found an unfinished picture");
    const double share = double(after - before) / double(passed);
    out += std::string(",\"") + (ticket ? "ticket" : "finish") + "\":{\"waitedMs\":" + std::to_string(ms) + ",\"processorShare\":" + std::to_string(share) + "}";
    ++checks; if (share >= 0.25) throw std::runtime_error("A wait for the GPU kept a processor busy" + out);
  }
  return "{\"case\":\"waiting\"" + out + "}";
}

// The card stops while it is waited for: a wait that sleeps still ends when the card goes on, says so soon when the card
// is gone, and gives a card up that does nothing for two seconds.
std::string waitingForACardThatStops() {
  constexpr uint32_t w = 640, h = 360;
  const std::vector<uint8_t> nv12(size_t(w) * h * 3 / 2, uint8_t(128));
  std::string out;
  enum { goesOn, gone, still };
  for (const int then : {goesOn, gone, still}) for (const bool ticket : {true, false}) {
    LosableCard losable;
    if (!losable.Make()) return "{\"case\":\"waitingForACardThatStops\",\"skipped\":\"no D3D11 on D3D12\"}";
    gpu::Converter converter(losable.card); std::shared_ptr<gpu::Frame> frame;
    require(SUCCEEDED(converter.FromSystem(nv12.data(), w, h, w, h, w, h, gpu::Colour{}, frame)), "Conversion on D3D12");
    converter.set_deferred(true);
    if (!converter.deferred()) return "{\"case\":\"waitingForACardThatStops\",\"skipped\":\"no fences on D3D12\"}";
    losable.Hang();
    require(SUCCEEDED(converter.FromSystem(nv12.data(), w, h, w, h, w, h, gpu::Colour{}, frame)), "Conversion that does not begin");
    const uint64_t number = converter.TakeTicket(); require(number && !converter.Completed(number), "Fixture: the card did not stop");
    std::thread later([&] { Sleep(200); if (then == goesOn) losable.GoOn(); else if (then == gone) losable.Lose(); });
    const auto began = std::chrono::steady_clock::now();
    const HRESULT waited = ticket ? converter.Wait(number) : converter.Finish();
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
    later.join(); losable.GoOn();
    require(waited == (then == goesOn ? S_OK : then == gone ? DXGI_ERROR_DEVICE_REMOVED : HRESULT_FROM_WIN32(ERROR_TIMEOUT)), "The wait did not say what became of the card");
    require(ms >= (then == still ? 1990 : 190) && ms < (then == still ? 4000 : 1500), "The wait ended too early or too late");
    out += (out.empty() ? "" : ",") + std::to_string(int(ms));
  }
  return "{\"case\":\"waitingForACardThatStops\",\"endedAfterMs\":[" + out + "]}";
}

// A card that went away while another desktop, or the picture that is held during a reconnect, still has its device: the
// stream that begins next gets a device that works.
std::string goneDevice() {
  Microsoft::WRL::ComPtr<IDXGIFactory4> factory; Microsoft::WRL::ComPtr<IDXGIAdapter> warp; LosableCard losable;
  if (!losable.Make() || FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)))) return "{\"case\":\"goneDevice\",\"skipped\":\"no D3D11 on D3D12\"}";
  const auto held = gpu::Device::Create(warp.Get()); require(held && gpu::Device::Create(warp.Get()) == held, "Not one device for an adapter");
  held->device = losable.card->device; losable.Lose();
  const auto next = gpu::Device::Create(warp.Get());
  require(next && next != held && SUCCEEDED(next->device->GetDeviceRemovedReason()), "The next stream got the device that is gone");
  require(gpu::Device::Create(warp.Get()) == next, "Not one device for the adapter after it");
  return "{\"case\":\"goneDevice\",\"replaced\":true}";
}

std::string selection() {
  gpu::SelectionOptions options; options.warp_render = true; options.allow_software_render = true;
  auto result = gpu::Select(nullptr, 1920, 1080, options);
  require(result.render && result.render->info.software, "WARP presentation was not selected for the test");
  // WARP / Basic Render Driver are never a hardware decoder.
  require(!result.decode || !result.decode->info.software, "A software adapter was chosen as a hardware decoder");
  const int expectedTier = result.decode ? (result.tier == gpu::kTierOther ? gpu::kTierOther : gpu::kTierRender) : gpu::kTierCpu;
  require(result.tier == expectedTier, "Tier does not follow the decoder");
  options.hardware_decode = false;
  result = gpu::Select(nullptr, 1920, 1080, options);
  require(!result.decode && result.tier == gpu::kTierCpu, "The user's CPU-decode setting was ignored");
  options.gpu_present = false;
  result = gpu::Select(nullptr, 1920, 1080, options);
  require(!result.render && !result.decode, "CPU presentation still created a render device");
  // Software render adapter without the test override: no GPU presentation.
  options = {}; options.warp_render = true;
  result = gpu::Select(nullptr, 1920, 1080, options);
  require(!result.render, "A software render adapter was used for GPU presentation");
  return std::string("{\"case\":\"selection\",\"hardwareDecoderOnThisPc\":") + (gpu::Select(nullptr, 1920, 1080, gpu::SelectionOptions{}).decode ? "true" : "false") + "}";
}
// tracks-v1: one output's own adapter choice, the conversion self-test the track
// engine runs at start, and the adapter lookup of a monitor.
std::string trackSelection(const std::shared_ptr<gpu::Device>& device) {
  gpu::Converter converter(device);
  require(gpu::ConversionSelfTest(converter), "The conversion self-test failed on a correct converter");
  gpu::SelectionOptions options; options.warp_render = true; options.allow_software_render = true;
  const auto plain = gpu::Select(nullptr, 1280, 720, options);
  // No monitor adapter: exactly Select.
  auto result = gpu::SelectForTrack(nullptr, nullptr, 1280, 720, options);
  require(bool(result.render) == bool(plain.render) && bool(result.decode) == bool(plain.decode) && result.tier == plain.tier, "Without a monitor adapter the track choice differs from Select");
  // A software monitor adapter (WARP / Basic Render Driver) never decodes or presents.
  Microsoft::WRL::ComPtr<IDXGIFactory1> factory; require(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))), "DXGI factory");
  unsigned hardware = 0, software = 0, chosenOnMonitorAdapter = 0;
  for (UINT index = 0;; ++index) {
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    if (factory->EnumAdapters1(index, &adapter) == DXGI_ERROR_NOT_FOUND) break;
    const auto info = gpu::Describe(adapter.Get());
    result = gpu::SelectForTrack(adapter.Get(), nullptr, 1280, 720, options);
    if (info.software) {
      ++software;
      require(bool(result.render) == bool(plain.render) && result.tier == plain.tier && (!result.decode || !result.decode->info.software), "A software monitor adapter changed the track choice");
    } else {
      ++hardware;
      // Chosen only if it really has an H.264 decoder; otherwise the usual order.
      if (result.decode && gpu::SameLuid(result.decode->info.luid, info.luid) && result.tier == gpu::kTierRender) {
        ++chosenOnMonitorAdapter;
        require(result.decode->SupportsH264(1280, 720) && result.render == result.decode && !result.decode->info.software, "The monitor adapter was chosen without a decoder");
      } else require(!result.decode || result.decode->SupportsH264(1280, 720), "A decoder device without an H.264 decoder was chosen");
    }
    // The user's setting off: the monitor adapter is not used for decoding.
    auto off = options; off.hardware_decode = false;
    result = gpu::SelectForTrack(adapter.Get(), nullptr, 1280, 720, off);
    require(!result.decode && result.tier == gpu::kTierCpu, "The CPU-decode setting was ignored for a track");
  }
  // The adapter that drives a monitor (null in a session without DXGI outputs).
  const HMONITOR primary = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
  MONITORINFO monitor{sizeof(monitor)}; require(primary && GetMonitorInfoW(primary, &monitor), "Primary monitor");
  const auto owner = gpu::AdapterForRect(monitor.rcMonitor);
  if (owner) require(gpu::Describe(owner.Get()).vendor != 0 || gpu::Describe(owner.Get()).software, "The monitor adapter cannot be described");
  require(!gpu::AdapterForRect(RECT{-30000, -30000, -29990, -29990}), "A rectangle outside every monitor found an adapter");
  return std::string("{\"case\":\"trackSelection\",\"hardwareAdapters\":") + std::to_string(hardware) + ",\"softwareAdapters\":" + std::to_string(software) +
         ",\"chosenOnMonitorAdapter\":" + std::to_string(chosenOnMonitorAdapter) + ",\"primaryMonitorAdapterFound\":" + (owner ? "true" : "false") + "}";
}
}  // namespace

int main() {
  try {
    HRESULT failure = S_OK;
    const auto device = gpu::Device::Create(nullptr, true, &failure);
    if (!device) { std::cout << "{\"kind\":\"gpu-video-smoke\",\"skipped\":\"no D3D11 WARP device\",\"hr\":" << failure << "}\n"; return 0; }
    const auto a = conversion(device), b = sharing(device), c = scalingAndOverlay(device), m = movesOnOverlay(device), r = restartOnOverlay(device), t = textureInput(device), g = waiting(device), s = waitingForACardThatStops(), n = goneDevice(), d = selection(), e = trackSelection(device);
    std::cout << "{\"kind\":\"gpu-video-smoke\",\"checks\":" << checks << ",\"adapter\":\"warp\",\"cases\":[" << a << ',' << b << ',' << c << ',' << m << ',' << r << ',' << t << ',' << g << ',' << s << ',' << n << ',' << d << ',' << e << "],\"realGpu\":false}\n";
    return 0;
  } catch (const std::exception& error) { std::cerr << "gpu video smoke: " << error.what() << '\n'; return 1; }
}
