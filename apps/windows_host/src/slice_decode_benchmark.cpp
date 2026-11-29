// Client decode time per picture against the slices of the stream (a manual benchmark, not a test).
//
// The Windows app decodes on the CPU with the Microsoft H.264 decoder in low-latency mode
// (apps/windows_client/windows/runner/remote_decoder.cpp: two worker threads). A low-latency decoder
// cannot work on several pictures at once, so a picture of one slice is decoded by one thread. Field
// 2026-11-30, a 120 fps game at 1920x1080 from NVENC (one slice a picture): 5.1 ms a picture on the
// viewing PC (decode and NV12 -> RGBA), its decoder 63 % busy, which held the stream at 120 of the
// display's 180 Hz. Here: a game-like 1920x1080 sequence encoded by x264 (Baseline, as every Host
// encoder) at 1 and at 4 slices, decoded by the same decoder at 1, 2, 4 and 8 worker threads.
// Nothing is captured, sent or saved; synthetic pixels only.
#include "media.hpp"
#include "../../../native/windows_video/color.hpp"
#include <mfapi.h>
#include <mferror.h>
#include <mftransform.h>
#include <codecapi.h>
#include <wmcodecdsp.h>
#include <wrl/client.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <random>
#include <vector>

namespace host { std::unique_ptr<EncoderImplementation> createX264Encoder(int width, int height, int fps, int bitrate, const X264Settings& settings); }
namespace {
using Clock = std::chrono::steady_clock;
void check(HRESULT hr, const char* what) { if (FAILED(hr)) { char text[128]; std::snprintf(text, sizeof(text), "%s (0x%08lx)", what, static_cast<unsigned long>(hr)); throw std::runtime_error(text); } }

// A game-like picture: a textured field that pans and a few objects that move, so most of it changes.
void picture(std::vector<uint8_t>& nv12, int width, int height, int frame) {
  const int pan = frame * 6;
  for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
    const int u = x + pan, v = y + pan / 3;
    nv12[size_t(y) * width + x] = uint8_t(96 + 60 * std::sin(u * 0.031) * std::cos(v * 0.027) + ((u * 7 + v * 13) & 31));
  }
  uint8_t* chroma = nv12.data() + size_t(width) * height;
  for (int y = 0; y < height / 2; ++y) for (int x = 0; x < width / 2; ++x) {
    chroma[size_t(y) * width + 2 * x] = uint8_t(128 + 40 * std::sin((x + pan / 2) * 0.05));
    chroma[size_t(y) * width + 2 * x + 1] = uint8_t(128 + 40 * std::cos((y + pan / 4) * 0.04));
  }
  for (int n = 0; n < 12; ++n) {
    const int cx = (frame * (5 + n) + n * 151) % (width - 120), cy = (frame * (3 + n) + n * 97) % (height - 120);
    for (int y = cy; y < cy + 100; ++y) for (int x = cx; x < cx + 100; ++x) nv12[size_t(y) * width + x] = uint8_t(20 + n * 18);
  }
}

struct Decoder {
  Microsoft::WRL::ComPtr<IMFTransform> mft; int width, height; DWORD outputSize = 0;
  Decoder(int w, int h, UINT32 workers) : width(w), height(h) {
    check(CoCreateInstance(CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mft)), "create decoder");
    Microsoft::WRL::ComPtr<ICodecAPI> codec; check(mft.As(&codec), "codec api");
    VARIANT value; VariantInit(&value); value.vt = VT_UI4; value.ulVal = 1; check(codec->SetValue(&CODECAPI_AVLowLatencyMode, &value), "low latency");
    value.ulVal = workers; codec->SetValue(&CODECAPI_AVDecNumWorkerThreads, &value);
    Microsoft::WRL::ComPtr<IMFMediaType> input; check(MFCreateMediaType(&input), "input type");
    input->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); input->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    MFSetAttributeSize(input.Get(), MF_MT_FRAME_SIZE, UINT32(w), UINT32(h)); MFSetAttributeRatio(input.Get(), MF_MT_FRAME_RATE, 120, 1);
    input->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    check(mft->SetInputType(0, input.Get(), 0), "set input");
    output();
    check(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0), "begin");
  }
  void output() {
    for (DWORD n = 0;; ++n) {
      Microsoft::WRL::ComPtr<IMFMediaType> type; check(mft->GetOutputAvailableType(0, n, &type), "output types");
      GUID subtype{}; type->GetGUID(MF_MT_SUBTYPE, &subtype);
      if (subtype == MFVideoFormat_NV12) { check(mft->SetOutputType(0, type.Get(), 0), "set output"); break; }
    }
    MFT_OUTPUT_STREAM_INFO info{}; check(mft->GetOutputStreamInfo(0, &info), "output info"); outputSize = std::max<DWORD>(info.cbSize, DWORD(width * height * 3 / 2));
  }
  // One coded picture in, its decoded picture out. Returns the milliseconds the decoder took.
  double decode(const std::vector<uint8_t>& bytes, int64_t time) {
    Microsoft::WRL::ComPtr<IMFSample> sample; check(MFCreateSample(&sample), "sample");
    Microsoft::WRL::ComPtr<IMFMediaBuffer> buffer; check(MFCreateMemoryBuffer(DWORD(bytes.size()), &buffer), "buffer");
    BYTE* data = nullptr; check(buffer->Lock(&data, nullptr, nullptr), "lock"); std::memcpy(data, bytes.data(), bytes.size()); buffer->Unlock(); buffer->SetCurrentLength(DWORD(bytes.size()));
    sample->AddBuffer(buffer.Get()); sample->SetSampleTime(time * 10); sample->SetSampleDuration(83333);
    const auto began = Clock::now();
    check(mft->ProcessInput(0, sample.Get(), 0), "process input");
    for (;;) {
      Microsoft::WRL::ComPtr<IMFSample> out; check(MFCreateSample(&out), "out sample");
      Microsoft::WRL::ComPtr<IMFMediaBuffer> outBuffer; check(MFCreateMemoryBuffer(outputSize, &outBuffer), "out buffer"); out->AddBuffer(outBuffer.Get());
      MFT_OUTPUT_DATA_BUFFER result{}; result.pSample = out.Get(); DWORD status = 0;
      const HRESULT hr = mft->ProcessOutput(0, 1, &result, &status);
      if (result.pEvents) result.pEvents->Release();
      if (hr == MF_E_TRANSFORM_STREAM_CHANGE) { output(); continue; }
      if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return -1;  // nothing out for this picture (must not happen in low latency)
      check(hr, "process output");
      return std::chrono::duration<double, std::milli>(Clock::now() - began).count();
    }
  }
};
}

int main() try {
  check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "com"); check(MFStartup(MF_VERSION), "mf");
  const int width = 1920, height = 1080, fps = 120, frames = 360, bitrate = 60000000;
  std::vector<uint8_t> nv12(size_t(width) * height * 3 / 2);
  std::printf("{\"kind\":\"slice-decode-benchmark\",\"size\":\"%dx%d\",\"fps\":%d,\"mbps\":%d,\"runs\":[\n", width, height, fps, bitrate / 1000000);
  bool first = true;
  for (const int slices : {1, 4}) {
    host::X264Settings settings = host::X264Settings::production(); settings.threads = slices;
    auto encoder = host::createX264Encoder(width, height, fps, bitrate, settings);
    std::vector<std::vector<uint8_t>> coded; size_t bytes = 0;
    for (int frame = 0; frame < frames; ++frame) {
      picture(nv12, width, height, frame); std::vector<host::Frame> out;
      encoder->encode(nv12.data(), uint64_t(frame) * 1000000 / fps + 1, out);
      for (auto& f : out) { bytes += f.bytes.size(); coded.push_back(std::move(f.bytes)); }
    }
    for (const UINT32 workers : {1u, 2u, 4u, 8u}) {
      Decoder decoder(width, height, workers); std::vector<double> ms;
      for (size_t n = 0; n < coded.size(); ++n) { const double t = decoder.decode(coded[n], int64_t(n) * 1000000 / fps); if (n >= 30 && t >= 0) ms.push_back(t); }
      std::sort(ms.begin(), ms.end()); double sum = 0; for (const double t : ms) sum += t;
      std::printf("%s{\"slices\":%d,\"workers\":%u,\"kbPerFrame\":%.1f,\"pictures\":%zu,\"meanMs\":%.2f,\"p50Ms\":%.2f,\"p95Ms\":%.2f,\"maxMs\":%.2f}", first ? "" : ",\n", slices, workers,
                  double(bytes) / 1000 / double(coded.size()), ms.size(), ms.empty() ? 0 : sum / double(ms.size()), ms.empty() ? 0 : ms[ms.size() / 2], ms.empty() ? 0 : ms[ms.size() * 95 / 100], ms.empty() ? 0 : ms.back());
      first = false;
    }
  }
  // The app converts every decoded picture to RGBA on the CPU (remote_decoder.cpp, color.hpp nv12ToRgba).
  { std::vector<uint8_t> rgba(size_t(width) * height * 4); picture(nv12, width, height, 7); std::vector<double> ms;
    for (int n = 0; n < 200; ++n) { const auto began = Clock::now(); multitap::video::nv12ToRgba(nv12.data(), rgba.data(), width, height, width, height, false, false); ms.push_back(std::chrono::duration<double, std::milli>(Clock::now() - began).count()); }
    std::sort(ms.begin(), ms.end()); std::printf(",\n{\"convert\":\"nv12ToRgba\",\"p50Ms\":%.2f,\"p95Ms\":%.2f}", ms[ms.size() / 2], ms[ms.size() * 95 / 100]); }
  std::printf("\n]}\n");
  MFShutdown(); CoUninitialize();
  return 0;
} catch (const std::exception& error) { std::fprintf(stderr, "ERROR: %s\n", error.what()); return 1; }
