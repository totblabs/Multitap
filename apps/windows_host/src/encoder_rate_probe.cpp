// encoder-rate-v1 probe: what the GPU encoder answers to a size and a frame rate, and what it holds.
//
// Opens the Host's own NVENC encoder (gpu::createEncoder) at every size and rate asked, codes generated pictures as
// fast as the card takes them, reads the level of the first SPS, and decodes every output with the app's own decoder
// (RemoteDecoder: the Microsoft software H.264 decoder, or with decode=2 the hardware decoder of the first graphics
// card, as the app uses it; "hardware" says which of the two made the last picture). One line of JSON per case. Generated pictures only: no
// desktop, file or screen is read. A measurement, not a test, and no proof of a real session.
//
//   MultitapHostEncoderRateProbe [sizes=1920x1080,2560x1440] [rates=60,120,144,165,180,240] [frames=300] [mbps=50] [decode=0|1|2]
#include "gpu_h264.hpp"
#include "remote_decoder.h"
#include "gpu_video.h"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
double millis(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }
std::vector<std::string> list(const std::string& text) { std::vector<std::string> out; std::stringstream in(text); std::string item; while (std::getline(in, item, ',')) if (!item.empty()) out.push_back(item); return out; }
double at(std::vector<double> values, double share) { if (values.empty()) return 0; std::sort(values.begin(), values.end()); return values[std::min(values.size() - 1, size_t(share * double(values.size())))]; }
double mean(const std::vector<double>& values) { double sum = 0; for (const double v : values) sum += v; return values.empty() ? 0 : sum / double(values.size()); }

// A picture that moves and changes: a gradient sliding sideways with blocks of new detail in every picture.
void picture(std::vector<uint8_t>& nv12, int width, int height, int index) {
  uint32_t seed = 0x9e3779b9u * uint32_t(index + 1);
  for (int y = 0; y < height; ++y) {
    uint8_t* row = nv12.data() + size_t(y) * size_t(width);
    for (int x = 0; x < width; ++x) row[x] = uint8_t(((x + index * 7) / 3 + y / 2) & 0xff);
  }
  for (int block = 0; block < (width * height) / 16384; ++block) {
    seed = seed * 1664525u + 1013904223u; const int bx = int((seed >> 8) % uint32_t(width - 32)), by = int((seed >> 20) % uint32_t(height - 32));
    for (int y = 0; y < 32; ++y) { uint8_t* row = nv12.data() + size_t(by + y) * size_t(width) + size_t(bx); for (int x = 0; x < 32; ++x) { seed = seed * 1664525u + 1013904223u; row[x] = uint8_t(seed >> 24); } }
  }
  uint8_t* chroma = nv12.data() + size_t(width) * size_t(height);
  for (int y = 0; y < height / 2; ++y) for (int x = 0; x < width; ++x) chroma[size_t(y) * size_t(width) + size_t(x)] = uint8_t(128 + (((x >> 5) + (y >> 4) + index) & 15));
}
}

int wmain(int argc, wchar_t** argv) {
  try {
    std::vector<std::string> sizes{"1920x1080"}, rates{"60", "120", "144", "165", "180", "240"}; int frames = 300, mbps = 50, decode = 1;
    for (int a = 1; a < argc; ++a) {
      std::string n; for (const wchar_t* c = argv[a]; *c; ++c) n.push_back(char(*c));
      if (n.rfind("sizes=", 0) == 0) sizes = list(n.substr(6));
      else if (n.rfind("rates=", 0) == 0) rates = list(n.substr(6));
      else if (n.rfind("frames=", 0) == 0) frames = std::stoi(n.substr(7));
      else if (n.rfind("mbps=", 0) == 0) mbps = std::stoi(n.substr(5));
      else if (n.rfind("decode=", 0) == 0) decode = std::stoi(n.substr(7));
      else throw std::runtime_error("Unknown option " + n);
    }
    if (frames < 10 || frames > 5000 || mbps < 1 || mbps > 100) throw std::runtime_error("frames 10-5000, mbps 1-100");
    host::Runtime runtime;
    std::shared_ptr<multitap::gpu::Device> decodeDevice;
    if (decode == 2) {
      Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
      if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) throw std::runtime_error("No DXGI factory");
      for (UINT index = 0; !decodeDevice; ++index) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter; if (factory->EnumAdapters1(index, &adapter) != S_OK) break;
        DXGI_ADAPTER_DESC1 description{}; if (FAILED(adapter->GetDesc1(&description)) || (description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
        decodeDevice = multitap::gpu::Device::Create(adapter.Get());
      }
      if (!decodeDevice) throw std::runtime_error("No graphics card for hardware decoding");
    }
    host::gpu::Selection selection; selection.mode = host::gpu::Mode::nvenc;
    for (const auto& size : sizes) {
      const auto cross = size.find('x'); if (cross == std::string::npos) throw std::runtime_error("Bad size " + size);
      const int width = std::stoi(size.substr(0, cross)), height = std::stoi(size.substr(cross + 1));
      if (width < 64 || height < 64 || width > 8192 || height > 4320 || ((width | height) & 1)) throw std::runtime_error("Bad size " + size);
      const uint64_t macroblocks = uint64_t((width + 15) / 16) * uint64_t((height + 15) / 16);
      std::vector<std::vector<uint8_t>> pictures(8, std::vector<uint8_t>(size_t(width) * size_t(height) * 3 / 2));
      for (int i = 0; i < int(pictures.size()); ++i) picture(pictures[size_t(i)], width, height, i);
      for (const auto& rate : rates) {
        const int fps = std::stoi(rate);
        std::cout << "{\"width\":" << width << ",\"height\":" << height << ",\"fps\":" << fps << ",\"macroblockRate\":" << macroblocks * uint64_t(fps);
        std::unique_ptr<host::EncoderImplementation> encoder;
        try { encoder = host::gpu::createEncoder(width, height, fps, mbps * 1000000, selection); }
        catch (const host::gpu::Failure& error) { std::cout << ",\"opened\":false,\"code\":" << error.code() << ",\"status\":" << error.gpuFailure().nativeStatus << ",\"reason\":\"" << error.what() << "\"}" << std::endl; continue; }
        catch (const std::exception& error) { std::cout << ",\"opened\":false,\"code\":" << host::gpu::failureCode(error) << ",\"reason\":\"" << error.what() << "\"}" << std::endl; continue; }
        std::vector<host::Frame> stream; std::vector<double> encodeMs; size_t bytes = 0; std::string failure;
        const auto begun = Clock::now();
        try {
          for (int i = 0; i < frames; ++i) {
            std::vector<host::Frame> out; const auto t0 = Clock::now();
            encoder->encode(pictures[size_t(i) % pictures.size()].data(), uint64_t(i) * 1000000 / uint64_t(fps) + 1, out);
            encodeMs.push_back(millis(Clock::now() - t0));
            for (auto& frame : out) { bytes += frame.bytes.size(); stream.push_back(std::move(frame)); }
          }
        } catch (const std::exception& error) { failure = error.what(); }
        const double seconds = millis(Clock::now() - begun) / 1000;
        const auto info = encoder->hardwareInfo();
        std::cout << ",\"opened\":true,\"statedMacroblockRate\":" << info.statedMacroblockRate << ",\"level\":" << int(info.level) << ",\"verified\":" << (info.hardwareVerified ? "true" : "false")
                  << ",\"frames\":" << stream.size() << ",\"encodeMeanMs\":" << mean(encodeMs) << ",\"encodeP95Ms\":" << at(encodeMs, 0.95) << ",\"encodeMaxMs\":" << at(encodeMs, 1.0)
                  << ",\"heldFps\":" << (seconds > 0 ? double(stream.size()) / seconds : 0) << ",\"mbpsAtRate\":" << (stream.empty() ? 0 : double(bytes) * 8 * fps / double(stream.size()) / 1e6);
        if (!failure.empty()) std::cout << ",\"encodeFailure\":\"" << failure << "\"";
        encoder.reset();
        if (decode && !stream.empty()) {
          multitap::RemoteDecoder decoder; multitap::RemoteDecoder::Options options; options.fps = uint32_t(fps); options.decode_device = decodeDevice;
          const HRESULT ready = decoder.Initialize(uint32_t(width), uint32_t(height), options);
          size_t decoded = 0; std::vector<double> decodeMs; HRESULT result = ready;
          if (SUCCEEDED(ready)) {
            for (const auto& frame : stream) {
              const auto t0 = Clock::now();
              result = decoder.Decode(frame.bytes.data(), frame.bytes.size(), frame.ptsUs, [&](multitap::DecodedFrame&&) { ++decoded; });
              decodeMs.push_back(millis(Clock::now() - t0));
              if (FAILED(result)) break;
            }
            if (SUCCEEDED(result)) result = decoder.Drain([&](multitap::DecodedFrame&&) { ++decoded; });
          }
          char code[16]; std::snprintf(code, sizeof(code), "0x%08lx", static_cast<unsigned long>(result));
          std::cout << ",\"hardware\":" << (decoder.hardware() ? "true" : "false") << ",\"decodeVendor\":" << decoder.vendor() << ",\"decoded\":" << decoded << ",\"decodeResult\":\"" << code << "\",\"decodeMeanMs\":" << mean(decodeMs) << ",\"decodeP95Ms\":" << at(decodeMs, 0.95) << ",\"decodeMaxMs\":" << at(decodeMs, 1.0);
        }
        std::cout << "}" << std::endl;
      }
    }
    return 0;
  } catch (const std::exception& error) { std::cerr << "fatal: " << error.what() << "\n"; return 1; }
}
