// Explicit probe only, for a Windows that is thrown away (administrator, in a signed-in session): plugs the Host's own speaker
// (speaker_device.hpp) in through the real controller and loopback server and does what it is told, one step after the other:
//   plug  prepare  start:S  unplug  default  play:S  compare:S  pressed:S  slack:MS  idle:S  load:S  quiet:S  volume  rounds:N  crash  sleep:MS  run:COMMAND
// compare plays into whatever is the default output and judges nothing (a real device of the same machine, or this one); pressed does
// so while another program keeps the whole machine at 70 % of its processor time, half of it in the kernel and on the disk; slack sets how
// late a transfer may come and still be caught up (speaker_device.hpp), for the next plug; quiet waits up to S seconds
// until the machine has been under a tenth of its processor time for 20 seconds one after the other.
// prepare makes only the controller ready, as the first plug of a Windows does (its driver's installation); start plugs in and plays at
// once, and says which programs were busy meanwhile.
// It plays a tone as any program does and listens to it in three places: what Windows sends the speaker, the loopback of the
// speaker as the default device, and process loopback. One JSON line a step; exit code 0 when every step did what it should.
//   --any-windows  takes the driver on Windows Server too (GitHub's machines have test signing on)
#include <winsock2.h>
#include "speaker_device.hpp"
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <endpointvolume.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmdeviceapi.h>
#include <timeapi.h>
#include <tlhelp32.h>
#include <wrl/client.h>
#include <wrl/implements.h>
#include <cmath>
#include <iostream>
#include <map>
#include <numbers>
#pragma comment(lib, "mmdevapi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "winmm.lib")
using namespace host;
using Microsoft::WRL::ComPtr;
namespace {
using Clock = std::chrono::steady_clock;
constexpr double toneLeft = 440, toneRight = 660, loud = 0.25;
double msSince(Clock::time_point from) { return std::chrono::duration<double, std::milli>(Clock::now() - from).count(); }
std::string hr(HRESULT value) { char text[16]; sprintf_s(text, "0x%08lX", static_cast<unsigned long>(value)); return text; }
// One line of results: numbers, truths and texts in the order they were put in.
class Line {
 public:
  explicit Line(const std::string& step) { text("step", step); }
  Line& number(const char* name, double value, int digits = 1) { std::ostringstream o; o << std::fixed << std::setprecision(digits) << value; return raw(name, o.str()); }
  Line& count(const char* name, int64_t value) { return raw(name, std::to_string(value)); }
  Line& truth(const char* name, bool value) { return raw(name, value ? "true" : "false"); }
  Line& text(const char* name, const std::string& value) { return raw(name, jsonQuote(value)); }
  Line& raw(const char* name, const std::string& value) { out_ += (out_.empty() ? "{\"" : ",\"") + std::string(name) + "\":" + value; return *this; }
  void say(bool ok) { all_ = all_ && ok; std::cout << out_ << ",\"ok\":" << (ok ? "true" : "false") << "}" << std::endl; }
  static bool all() { return all_; }
 private:
  std::string out_; static inline bool all_ = true;
};
// Whether a tone goes on without a break. A sine obeys x[n+1] = 2cos(w)x[n] - x[n-1]; a sample that is missing, twice or silent does
// not, on one channel or the other. Breaks closer than 10 ms are one; those of the first 50 ms are counted apart.
class Tone {
 public:
  void sample(double left, double right) {
    const bool sound = std::abs(left) > 0.002 || std::abs(right) > 0.002;
    if (sound) { if (!first_) first_ = frames_ + 1; last_ = frames_ + 1; if (silent_ > 48) { holes_++; longestHole_ = std::max(longestHole_, silent_); } silent_ = 0; waves_ += waiting_; waiting_ = 0; square_ += left * left + right * right; ++heard_; } else if (first_) ++silent_;
    if (first_ && frames_ + 1 > first_ + 1) {
      const double a = left - 2 * std::cos(2 * std::numbers::pi * toneLeft / 48000) * l1_ + l2_, b = right - 2 * std::cos(2 * std::numbers::pi * toneRight / 48000) * r1_ + r2_;
      if (std::max(std::abs(a), std::abs(b)) > 0.0015) { if (frames_ > brokenAt_ + 480) { if (frames_ < first_ + 2400) ++early_; else breaksAt_.push_back(frames_); } brokenAt_ = frames_; }
      if (frames_ >= first_ + 2400 && l1_ < 0 && left >= 0) ++waiting_;
    }
    l2_ = l1_; l1_ = left; r2_ = r1_; r1_ = right; ++frames_;
  }
  // The end of the tone is a break too, and no fault.
  int64_t breaks() const { return std::count_if(breaksAt_.begin(), breaksAt_.end(), [&](int64_t at) { return at + 2400 < last_; }); }
  int64_t frames() const { return frames_; }
  double soundMs() const { return first_ ? double(last_ - first_ + 1) / 48 : 0; }
  double rms() const { return heard_ ? std::sqrt(square_ / double(heard_) / 2) : 0; }
  double hertz() const { return waves_ > 1 && last_ > first_ + 2400 ? double(waves_) * 48000 / double(last_ - first_ - 2400) : 0; }
  std::string json() const {
    std::ostringstream o; o << std::fixed << std::setprecision(2) << "{\"frames\":" << frames_ << ",\"soundMs\":" << soundMs() << ",\"hertz\":" << hertz() << ",\"rms\":" << std::setprecision(4) << rms() << ",\"startBreaks\":" << early_ << ",\"breaks\":" << breaks() << ",\"holes\":" << holes_ << ",\"longestHoleMs\":" << double(longestHole_) / 48 << ",\"breaksAtMs\":[";
    for (size_t i = 0; i < breaksAt_.size() && i < 12; ++i) o << (i ? "," : "") << std::setprecision(0) << double(breaksAt_[i] - first_) / 48; o << "]}"; return o.str();
  }
 private:
  int64_t frames_ = 0, first_ = 0, last_ = 0, silent_ = 0, holes_ = 0, longestHole_ = 0, heard_ = 0, waves_ = 0, waiting_ = 0, early_ = 0, brokenAt_ = -1000; double l1_ = 0, l2_ = 0, r1_ = 0, r2_ = 0, square_ = 0; std::vector<int64_t> breaksAt_;
};
struct Shown { HRESULT result = E_FAIL; std::wstring name, id; ComPtr<IMMDevice> device; explicit operator bool() const { return SUCCEEDED(result); } bool ours() const { return name.find(L"Multitap Speaker") != std::wstring::npos; } };
Shown defaultOutput() {
  Shown out; ComPtr<IMMDeviceEnumerator> all;
  out.result = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&all)); if (FAILED(out.result)) return out;
  out.result = all->GetDefaultAudioEndpoint(eRender, eConsole, &out.device); if (FAILED(out.result)) return out;
  LPWSTR id = nullptr; if (SUCCEEDED(out.device->GetId(&id)) && id) { out.id = id; CoTaskMemFree(id); }
  ComPtr<IPropertyStore> store; PROPVARIANT value; PropVariantInit(&value);
  if (SUCCEEDED(out.device->OpenPropertyStore(STGM_READ, &store)) && SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &value)) && value.vt == VT_LPWSTR) out.name = value.pwszVal;
  PropVariantClear(&value); return out;
}
int activeOutputs() {
  ComPtr<IMMDeviceEnumerator> all; ComPtr<IMMDeviceCollection> list; UINT count = 0;
  if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&all))) || FAILED(all->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &list)) || FAILED(list->GetCount(&count))) return -1;
  return int(count);
}
bool until(const std::function<bool()>& condition, int milliseconds) {
  const auto from = Clock::now();
  while (!condition()) { if (msSince(from) > milliseconds) return false; Sleep(5); }
  return true;
}
WAVEFORMATEX stereo() { return {WAVE_FORMAT_IEEE_FLOAT, 2, 48000, 48000 * 8, 8, 32, 0}; }
// A program that plays: shared mode, woken by Windows when it may write, 100 ms of sound ahead.
struct Played { HRESULT result = S_OK; const char* at = ""; int64_t frames = 0, empty = 0; double ms = 0, firstMs = 0, longestWakeMs = 0; };   // empty: how often it came back to a buffer that had run dry, which is its own fault
Played play(double seconds, const std::atomic<bool>* stop = nullptr) {
  Played out; const auto begun = Clock::now(); auto shown = defaultOutput(); if (!shown) { out.result = shown.result; out.at = "default"; return out; }
  ComPtr<IAudioClient> client; ComPtr<IAudioRenderClient> render; auto format = stereo(); UINT32 size = 0; HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  const auto step = [&](const char* at, HRESULT result) { if (SUCCEEDED(out.result)) { out.result = result; if (FAILED(result)) out.at = at; } return SUCCEEDED(out.result); };
  if (step("activate", shown.device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.GetAddressOf()))) &&
      step("initialize", client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 1000000, 0, &format, nullptr)) &&
      step("event", client->SetEventHandle(event)) && step("size", client->GetBufferSize(&size)) && step("service", client->GetService(IID_PPV_ARGS(&render)))) {
    bool started = false; auto woken = Clock::now(); const int64_t whole = int64_t(seconds * 48000);
    while (out.frames < whole && !(stop && *stop)) {
      UINT32 held = 0; if (!step("padding", client->GetCurrentPadding(&held))) break; if (started && !held) ++out.empty;
      const UINT32 room = UINT32(std::min<int64_t>(size - held, whole - out.frames));
      if (room) {
        BYTE* data = nullptr; if (!step("buffer", render->GetBuffer(room, &data))) break;
        auto* samples = reinterpret_cast<float*>(data);
        for (UINT32 i = 0; i < room; ++i) { const double t = double(out.frames + i) / 48000 * 2 * std::numbers::pi; samples[i * 2] = float(loud * std::sin(t * toneLeft)); samples[i * 2 + 1] = float(loud * std::sin(t * toneRight)); }
        if (!step("release", render->ReleaseBuffer(room, 0))) break; out.frames += room;
      }
      if (!started) { if (!step("start", client->Start())) break; started = true; out.firstMs = msSince(begun); woken = Clock::now(); }
      if (WaitForSingleObject(event, 2000) != WAIT_OBJECT_0) { step("no wake for 2 s", HRESULT_FROM_WIN32(ERROR_TIMEOUT)); break; }
      out.longestWakeMs = std::max(out.longestWakeMs, msSince(woken)); woken = Clock::now();
    }
    if (SUCCEEDED(out.result)) for (int i = 0; i < 200; ++i) { UINT32 held = 0; if (FAILED(client->GetCurrentPadding(&held)) || !held) break; Sleep(5); }
    if (started) client->Stop();
  }
  CloseHandle(event); out.ms = msSince(begun); return out;
}
class Activation final : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, Microsoft::WRL::FtmBase, IActivateAudioInterfaceCompletionHandler> {
 public:
  Activation() : done(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {} ~Activation() { CloseHandle(done); }
  HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation* operation) override {
    ComPtr<IUnknown> unknown; HRESULT activated = E_FAIL; result = operation->GetActivateResult(&activated, &unknown); if (SUCCEEDED(result)) result = activated; if (SUCCEEDED(result)) result = unknown.As(&client); SetEvent(done); return S_OK;
  }
  HANDLE done; HRESULT result = E_PENDING; ComPtr<IAudioClient> client;
};
// Listens until it is stopped: the default device's loopback, or what this process plays (process loopback).
struct Listened { HRESULT result = S_OK; Tone tone; int64_t packets = 0, silent = 0, discontinuities = 0; double longestWaitMs = 0; std::string format; };
void listen(bool process, const std::atomic<bool>& stop, std::atomic<int>& open, Listened& out) {
  (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED); ComPtr<IAudioClient> client; ComPtr<IAudioCaptureClient> capture; auto format = stereo(); WAVEFORMATEX* mix = nullptr; DWORD flags = AUDCLNT_STREAMFLAGS_LOOPBACK;
  if (process) {
    AUDIOCLIENT_ACTIVATION_PARAMS parameters{}; parameters.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK; parameters.ProcessLoopbackParams = {GetCurrentProcessId(), PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE};
    PROPVARIANT value{}; value.vt = VT_BLOB; value.blob.cbSize = sizeof(parameters); value.blob.pBlobData = reinterpret_cast<BYTE*>(&parameters);
    const auto handler = Microsoft::WRL::Make<Activation>(); ComPtr<IActivateAudioInterfaceAsyncOperation> operation;
    out.result = ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient), &value, handler.Get(), &operation);
    if (SUCCEEDED(out.result)) { WaitForSingleObject(handler->done, 5000); out.result = handler->result; client = handler->client; }
  } else {
    auto shown = defaultOutput(); out.result = shown.result; if (shown) out.result = shown.device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.GetAddressOf()));
    if (SUCCEEDED(out.result) && SUCCEEDED(client->GetMixFormat(&mix))) out.format = std::to_string(mix->nSamplesPerSec) + "/" + std::to_string(mix->nChannels) + "/" + std::to_string(mix->wBitsPerSample);
  }
  if (SUCCEEDED(out.result)) out.result = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM, 2000000, 0, &format, nullptr);
  if (SUCCEEDED(out.result)) out.result = client->GetService(IID_PPV_ARGS(&capture)); if (SUCCEEDED(out.result)) out.result = client->Start(); ++open;
  auto last = Clock::now(); bool any = false;
  while (SUCCEEDED(out.result)) {
    UINT32 frames = 0; const bool over = stop; out.result = capture->GetNextPacketSize(&frames); if (FAILED(out.result)) break; if (!frames) { if (over) break; Sleep(3); continue; }
    BYTE* data = nullptr; DWORD flagged = 0; out.result = capture->GetBuffer(&data, &frames, &flagged, nullptr, nullptr); if (FAILED(out.result)) break;
    if (any) { out.longestWaitMs = std::max(out.longestWaitMs, msSince(last)); if (flagged & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) ++out.discontinuities; } last = Clock::now(); any = true; ++out.packets; if (flagged & AUDCLNT_BUFFERFLAGS_SILENT) ++out.silent;
    const auto* samples = reinterpret_cast<const float*>(data); for (UINT32 i = 0; i < frames; ++i) out.tone.sample(flagged & AUDCLNT_BUFFERFLAGS_SILENT ? 0 : samples[i * 2], flagged & AUDCLNT_BUFFERFLAGS_SILENT ? 0 : samples[i * 2 + 1]);
    out.result = capture->ReleaseBuffer(frames);
  }
  if (client) client->Stop(); if (mix) CoTaskMemFree(mix); CoUninitialize();
}
// Processor time in milliseconds: this process, Windows' sound engine, the kernel's own process, and everything that was busy.
struct Busy { double own = 0, engine = 0, kernel = 0, all = 0; Clock::time_point at; };
double processMs(DWORD id) {
  const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id); FILETIME a, b, k{}, u{}; if (!process) return 0;
  const bool ok = GetProcessTimes(process, &a, &b, &k, &u) != FALSE; CloseHandle(process); const auto t = [](FILETIME f) { return double(uint64_t(f.dwHighDateTime) << 32 | f.dwLowDateTime) / 10000; }; return ok ? t(k) + t(u) : 0;
}
Busy busy() {
  Busy out; out.at = Clock::now(); out.own = processMs(GetCurrentProcessId()); out.kernel = processMs(4); FILETIME idle{}, kernel{}, user{}; GetSystemTimes(&idle, &kernel, &user);
  const auto t = [](FILETIME f) { return double(uint64_t(f.dwHighDateTime) << 32 | f.dwLowDateTime) / 10000; }; out.all = t(kernel) + t(user) - t(idle);
  const HANDLE list = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0); PROCESSENTRY32W entry{}; entry.dwSize = sizeof(entry);
  if (list != INVALID_HANDLE_VALUE) { for (BOOL ok = Process32FirstW(list, &entry); ok; ok = Process32NextW(list, &entry)) if (!_wcsicmp(entry.szExeFile, L"audiodg.exe")) out.engine += processMs(entry.th32ProcessID); CloseHandle(list); } return out;
}
// Processor time of every program so far, by its number.
std::map<DWORD, std::pair<std::string, double>> programs() {
  std::map<DWORD, std::pair<std::string, double>> out; const HANDLE list = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0); PROCESSENTRY32W entry{}; entry.dwSize = sizeof(entry);
  if (list != INVALID_HANDLE_VALUE) { for (BOOL ok = Process32FirstW(list, &entry); ok; ok = Process32NextW(list, &entry)) out[entry.th32ProcessID] = {utf8(entry.szExeFile), processMs(entry.th32ProcessID)}; CloseHandle(list); } return out;
}
// The eight that took the most between two looks, in milliseconds of one processor. What began and ended in between is not seen.
std::string busiest(const std::map<DWORD, std::pair<std::string, double>>& from, const std::map<DWORD, std::pair<std::string, double>>& to) {
  std::vector<std::pair<double, std::string>> all; for (const auto& [id, one] : to) { const auto was = from.find(id); all.push_back({one.second - (was == from.end() || was->second.first != one.first ? 0 : was->second.second), one.first + " " + std::to_string(id)}); }
  std::sort(all.rbegin(), all.rend()); std::string out = "["; for (size_t i = 0; i < all.size() && i < 8 && all[i].first >= 15; ++i) out += (i ? "," : "") + jsonQuote(all[i].second + " " + std::to_string(int(all[i].first)) + " ms"); return out + "]";
}
// In percent of one processor.
std::string spent(const Busy& from, const Busy& to) {
  const double ms = std::chrono::duration<double, std::milli>(to.at - from.at).count(); std::ostringstream o; o << std::fixed << std::setprecision(2) << "{\"own\":" << (to.own - from.own) * 100 / ms << ",\"audiodg\":" << (to.engine - from.engine) * 100 / ms << ",\"system\":" << (to.kernel - from.kernel) * 100 / ms << ",\"all\":" << (to.all - from.all) * 100 / ms << "}"; return o.str();
}
// What Windows sends the speaker. It writes on the connection's thread, and is read when nothing plays.
struct Arrived {
  std::mutex mutex; Tone tone; int64_t transfers = 0, bytes = 0; double longestWaitMs = 0; Clock::time_point last; std::vector<std::string> asked; size_t smallest = SIZE_MAX, largest = 0;
  void reset() { std::lock_guard lock(mutex); tone = {}; transfers = bytes = 0; longestWaitMs = 0; smallest = SIZE_MAX; largest = 0; }
  void sound(const usb::Bytes& data) {
    std::lock_guard lock(mutex); if (transfers) longestWaitMs = std::max(longestWaitMs, msSince(last)); last = Clock::now(); ++transfers; bytes += int64_t(data.size()); smallest = std::min(smallest, data.size()); largest = std::max(largest, data.size());
    const auto* p = reinterpret_cast<const int16_t*>(data.data()); for (size_t i = 0; i + 3 < data.size(); i += 4) { tone.sample(p[0] / 32768.0, p[1] / 32768.0); p += 2; }
  }
};
std::string counts(const usb::SpeakerDeviceCore& core) {
  const auto c = core.counted(); std::ostringstream o; o << std::fixed << std::setprecision(2) << "{\"transfers\":" << c.transfers << ",\"packets\":" << c.packets << ",\"completed\":" << c.completed << ",\"cancelled\":" << c.cancelled << ",\"gaps\":" << c.gaps
    << ",\"latestMs\":" << std::chrono::duration<double, std::milli>(c.latest).count() << ",\"longestAheadMs\":" << std::chrono::duration<double, std::milli>(c.longestAhead).count() << ",\"controls\":" << c.controls << ",\"stalled\":" << c.stalled << ",\"lastStalled\":" << c.lastStalled << "}"; return o.str();
}
// This program once more, with another task; it ends with its owner's turn.
struct Child {
  PROCESS_INFORMATION process{}; bool born = false;
  explicit Child(const std::wstring& arguments) { wchar_t self[MAX_PATH]{}; GetModuleFileNameW(nullptr, self, MAX_PATH); std::wstring command = L"\"" + std::wstring(self) + L"\" " + arguments; STARTUPINFOW start{}; start.cb = sizeof(start); born = CreateProcessW(self, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &start, &process) != FALSE; }
  void end() { if (born) { TerminateProcess(process.hProcess, 9); WaitForSingleObject(process.hProcess, 5000); CloseHandle(process.hProcess); CloseHandle(process.hThread); } born = false; }
  ~Child() { end(); }
};
void calculate() { volatile double x = 1; for (;;) for (int n = 0; n < 1000; ++n) x = std::sqrt(x + n); }
// A share of every 20 milliseconds of one processor: every other thread calculates, the rest lets the kernel give and take memory, and the first also
// writes through to the disk, and sets that share twice a second by what the whole machine does.
void pressing(unsigned which) {
  wchar_t folder[MAX_PATH]{}, name[MAX_PATH]{}; GetTempPathW(MAX_PATH, folder); HANDLE file = INVALID_HANDLE_VALUE; volatile double x = 1; static char block[1 << 18]{};
  if (which == 0 && GetTempFileNameW(folder, L"spk", 0, name)) file = CreateFileW(name, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_FLAG_WRITE_THROUGH | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
  static std::atomic<double> share{13}; auto looked = busy(); timeBeginPeriod(1);
  for (;;) {
    if (which == 0 && msSince(looked.at) > 500) { const auto now = busy(); const double whole = (now.all - looked.all) / std::chrono::duration<double, std::milli>(now.at - looked.at).count() / std::thread::hardware_concurrency(); looked = now; share = std::clamp(share + (0.7 - whole) * 8, 1.0, 19.0); }
    const double work = share;
    for (const auto from = Clock::now(); msSince(from) < work;) {
      if (which % 2) { for (int n = 0; n < 1000; ++n) x = std::sqrt(x + n); continue; }
      if (auto* memory = static_cast<char*>(VirtualAlloc(nullptr, 1 << 20, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))) { for (int at = 0; at < 1 << 20; at += 4096) memory[at] = 1; VirtualFree(memory, 0, MEM_RELEASE); }
      DWORD wrote = 0; if (file != INVALID_HANDLE_VALUE) { SetFilePointer(file, 0, nullptr, FILE_BEGIN); WriteFile(file, block, sizeof(block), &wrote, nullptr); }
    }
    Sleep(DWORD(std::max(1.0, 20 - work)));
  }
}
DWORD handles() { DWORD count = 0; GetProcessHandleCount(GetCurrentProcess(), &count); return count; }
}  // namespace

int main(int argc, char** argv) {
  std::vector<std::string> steps; bool any = false, hold = false, burn = false, press = false;
  for (int i = 1; i < argc; ++i) { const std::string one = argv[i]; if (one == "--any-windows") any = true; else if (one == "--hold") hold = true; else if (one == "--burn") burn = true; else if (one == "--press") press = true; else steps.push_back(one); }
  WSADATA wsa{}; if (WSAStartup(MAKEWORD(2, 2), &wsa) || FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) { std::cout << "{\"step\":\"begin\",\"ok\":false}\n"; return 1; }
  Arrived arrived; usb::SpeakerDevice::Options options; if (any) options.driver.platformSupported = [] { return true; };
  usb::SpeakerDevice speaker(options);
  speaker.listened().heard = [&](const usb::Bytes& data) { arrived.sound(data); };
  speaker.listened().asked = [&](const uint8_t* s, const usb::Bytes& sent, bool stalled) {
    std::lock_guard lock(arrived.mutex); if (arrived.asked.size() >= 400) return; char text[64]; sprintf_s(text, "%02X %02X %04X %04X %u", s[0], s[1], s[2] | s[3] << 8, s[4] | s[5] << 8, s[6] | s[7] << 8);
    std::string line = text; if (!sent.empty()) line += " = " + usb::hexOf(sent.data(), std::min<size_t>(sent.size(), 8)); arrived.asked.push_back(line + (stalled ? " STALL" : ""));
  };
  const auto asked = [&] { std::lock_guard lock(arrived.mutex); std::string out = "["; for (const auto& one : arrived.asked) out += (out.size() > 1 ? "," : "") + jsonQuote(one); arrived.asked.clear(); return out + "]"; };
  const auto told = [&] { std::lock_guard lock(arrived.mutex); std::ostringstream o; o << std::fixed << std::setprecision(1) << "{\"tone\":" << arrived.tone.json() << ",\"transfers\":" << arrived.transfers << ",\"smallest\":" << (arrived.transfers ? arrived.smallest : 0) << ",\"largest\":" << arrived.largest << ",\"longestWaitMs\":" << arrived.longestWaitMs << "}"; return o.str(); };
  // Plugs it in and waits until it is what programs play into.
  struct Plug { bool asked = false, plugged = false, ready = false, heard = false; double pluggedMs = 0, readyMs = 0, defaultMs = 0; };
  const auto plugIn = [&](int seconds) {
    Plug p; const auto from = Clock::now(); p.asked = speaker.plug(); if (!p.asked) return p;
    p.plugged = until([&] { return speaker.plugged() || (speaker.idle() && speaker.failure()); }, seconds * 1000) && speaker.plugged(); p.pluggedMs = msSince(from); if (!p.plugged) return p;
    p.ready = until([&] { return speaker.ready(); }, seconds * 1000); p.readyMs = msSince(from);
    p.heard = until([&] { const auto now = defaultOutput(); return now && now.ours(); }, seconds * 1000); p.defaultMs = msSince(from); return p;
  };
  if (burn) { for (unsigned i = 1; i < std::thread::hardware_concurrency() * 2; ++i) std::thread(calculate).detach(); calculate(); }
  if (press) { for (unsigned i = 1; i < std::thread::hardware_concurrency(); ++i) std::thread(pressing, i).detach(); pressing(0); }
  if (hold) { const auto p = plugIn(60); std::cout << "{\"step\":\"hold\",\"heard\":" << (p.heard ? "true" : "false") << "}" << std::endl; Sleep(120000); return 0; }
  // Plays for [seconds] and listens in all three places.
  const auto playing = [&](const char* name, double seconds, bool strict) {
    arrived.reset(); const auto into = defaultOutput(); std::atomic<bool> stop{false}; std::atomic<int> open{0}; Listened endpoint, process;
    std::thread one([&] { listen(false, stop, open, endpoint); }), two([&] { listen(true, stop, open, process); }); until([&] { return open == 2; }, 8000);
    const auto before = speaker.core().counted(); const auto from = busy(); const auto played = play(seconds); const auto to = busy(); Sleep(300); stop = true; one.join(); two.join(); const auto after = speaker.core().counted();
    std::string device = told(); int64_t breaks = 0; double ms = 0; { std::lock_guard lock(arrived.mutex); breaks = arrived.tone.breaks(); ms = arrived.tone.soundMs(); }
    const auto fine = [&](const Tone& tone) { return tone.breaks() == 0 && std::abs(tone.soundMs() - seconds * 1000) < 60 && std::abs(tone.hertz() - toneLeft) < 0.5; };
    Line line(name); line.text("device", utf8(into.name)).number("seconds", seconds).count("slackMs", speaker.core().slack.count()).text("played", hr(played.result)).text("playedAt", played.at).count("playedFrames", played.frames).number("playedMs", played.ms).number("startMs", played.firstMs).count("ranDry", played.empty).number("longestWakeMs", played.longestWakeMs).raw("speaker", device).number("arrivedMs", ms)
      .text("endpoint", hr(endpoint.result)).text("mix", endpoint.format).raw("endpointTone", endpoint.tone.json()).count("endpointPackets", endpoint.packets).count("endpointDiscontinuities", endpoint.discontinuities).number("endpointLongestWaitMs", endpoint.longestWaitMs)
      .text("process", hr(process.result)).raw("processTone", process.tone.json()).count("processDiscontinuities", process.discontinuities).number("processLongestWaitMs", process.longestWaitMs)
      .raw("cpu", spent(from, to)).count("gaps", int64_t(after.gaps) - before.gaps).raw("core", counts(speaker.core()));
    line.say(SUCCEEDED(played.result) && (!strict || (ms > 0 && breaks == 0 && std::abs(ms - seconds * 1000) < 60 && fine(endpoint.tone) && std::abs(played.ms - seconds * 1000) < 500)));
  };
  for (const auto& step : steps) {
    const auto colon = step.find(':'); const std::string name = step.substr(0, colon), rest = colon == std::string::npos ? "" : step.substr(colon + 1); const double number = atof(rest.c_str());
    if (name == "default") { const auto now = defaultOutput(); Line(step).text("default", hr(now.result)).text("name", utf8(now.name)).text("id", utf8(now.id)).count("outputs", activeOutputs()).truth("ours", now.ours()).say(true); }
    else if (name == "plug") {
      const auto p = plugIn(60); Line line(step); line.truth("possible", speaker.possible()).truth("asked", p.asked).truth("plugged", p.plugged).truth("ready", p.ready).truth("heard", p.heard).number("pluggedMs", p.pluggedMs).number("readyMs", p.readyMs).number("defaultMs", p.defaultMs).count("failure", speaker.failure());
      Sleep(1500); const auto now = defaultOutput(); line.text("default", hr(now.result)).text("name", utf8(now.name)).count("outputs", activeOutputs());
      ComPtr<IAudioEndpointVolume> volume; if (now && SUCCEEDED(now.device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(volume.GetAddressOf())))) { DWORD support = 0; float scalar = 0, low = 0, high = 0, by = 0; BOOL mute = FALSE; volume->QueryHardwareSupport(&support); volume->GetMasterVolumeLevelScalar(&scalar); volume->GetVolumeRange(&low, &high, &by); volume->GetMute(&mute); line.count("volumeInDevice", support).number("slider", scalar, 2).number("lowDb", low).number("highDb", high).truth("mute", mute); }
      line.raw("core", counts(speaker.core())).raw("asked", asked()).say(p.heard);
    }
    else if (name == "prepare") {
      std::atomic<bool> stopping{false}; const auto from = Clock::now(); const auto before = programs(); const auto a = busy(); const auto result = usb::prepareController(options.driver, stopping, false); const double ms = msSince(from);
      Line(step).count("result", int64_t(result)).number("tookMs", ms).raw("cpu", spent(a, busy())).raw("busiest", busiest(before, programs())).say(result == usb::Prepare::ready);
    }
    else if (name == "start") {
      const auto before = programs(); const auto p = plugIn(60); const auto heard = programs(); Line(step + " plugged").truth("heard", p.heard).number("pluggedMs", p.pluggedMs).number("readyMs", p.readyMs).number("defaultMs", p.defaultMs).raw("busiest", busiest(before, heard)).say(p.heard);
      playing(step.c_str(), number, false); Line(step + " busiest").raw("busiest", busiest(heard, programs())).say(true);
    }
    else if (name == "unplug") { const auto from = Clock::now(); speaker.unplug(); const double ms = msSince(from); const bool gone = until([&] { return !defaultOutput().ours(); }, 15000); const double goneMs = msSince(from); const auto now = defaultOutput(); Line(step).number("unplugMs", ms).truth("gone", gone).number("goneMs", goneMs).text("default", hr(now.result)).text("name", utf8(now.name)).count("outputs", activeOutputs()).count("ports", int64_t(usb::vhciPorts().size())).say(gone && !speaker.plugged()); }
    else if (name == "play") playing(step.c_str(), number, true);
    else if (name == "compare") playing(step.c_str(), number, false);
    else if (name == "pressed") { Child other(L"--press"); Sleep(1500); playing(step.c_str(), number, false); }
    else if (name == "slack") { speaker.listened().slack = std::chrono::milliseconds(int(number)); Line(step).say(!speaker.plugged()); }
    else if (name == "quiet") {
      const auto from = Clock::now(); int calm = 0; double most = 0, last = 0; const double tenth = std::thread::hardware_concurrency() * 10.0;
      while (calm < 20 && msSince(from) < number * 1000) { const auto a = busy(); Sleep(1000); const auto b = busy(); last = (b.all - a.all) * 100 / std::chrono::duration<double, std::milli>(b.at - a.at).count(); most = std::max(most, last); calm = last < tenth ? calm + 1 : 0; }
      Line(step).truth("quiet", calm >= 20).number("waitedMs", msSince(from)).number("mostBusy", most).number("lastBusy", last).say(true);
    }
    else if (name == "idle") { const auto c = speaker.core().counted(); const auto from = busy(); Sleep(DWORD(number * 1000)); const auto to = busy(); const auto d = speaker.core().counted(); Line(step).truth("plugged", speaker.plugged()).truth("playing", speaker.core().playing()).count("transfers", int64_t(d.transfers) - c.transfers).raw("cpu", spent(from, to)).say(true); }
    // Another program with twice as many threads as processors that only calculate, at the priority of any program.
    else if (name == "load") { Child other(L"--burn"); Sleep(1500); playing(step.c_str(), number, false); }
    // What the slider and the mute do to each place.
    else if (name == "volume") {
      const auto now = defaultOutput(); ComPtr<IAudioEndpointVolume> volume; if (!now || FAILED(now.device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(volume.GetAddressOf())))) { Line(step).say(false); continue; }
      (void)asked(); float was = 1; volume->GetMasterVolumeLevelScalar(&was); const struct { const char* name; float slider; BOOL mute; } cases[] = {{"full", 1.f, FALSE}, {"quarter", .25f, FALSE}, {"muted", 1.f, TRUE}};
      for (const auto& one : cases) { volume->SetMasterVolumeLevelScalar(one.slider, nullptr); volume->SetMute(one.mute, nullptr); Sleep(200); const auto level = speaker.core().level(); playing((step + " " + one.name + " " + std::to_string(level.volume[0]) + "/" + std::to_string(level.volume[1]) + (level.mute ? " mute" : "")).c_str(), 2, false); }
      volume->SetMute(FALSE, nullptr); volume->SetMasterVolumeLevelScalar(was, nullptr); Line(step + " asked").raw("asked", asked()).say(true);
    }
    else if (name == "rounds") {
      int good = 0; double slowest = 0, slowestGone = 0, sum = 0; const DWORD before = handles(); DWORD after = 0; std::string bad;
      for (int i = 0; i < int(number); ++i) {
        const auto p = plugIn(30); arrived.reset(); const auto played = p.heard ? play(0.5) : Played{E_FAIL}; double ms = 0; { std::lock_guard lock(arrived.mutex); ms = arrived.tone.soundMs(); }
        const auto from = Clock::now(); speaker.unplug(); const bool gone = until([&] { return !defaultOutput().ours(); }, 15000); const double goneMs = msSince(from);
        const bool ok = p.heard && SUCCEEDED(played.result) && ms > 300 && gone && usb::keptPorts().empty() && usb::vhciPorts().empty(); good += ok; sum += p.defaultMs; slowest = std::max(slowest, p.defaultMs); slowestGone = std::max(slowestGone, goneMs); if (i == 2) after = handles();
        if (!ok && bad.size() < 600) bad += "round " + std::to_string(i + 1) + ": heard " + std::to_string(p.heard) + " played " + hr(played.result) + " " + played.at + " sound " + std::to_string(int(ms)) + " ms gone " + std::to_string(gone) + " failure " + std::to_string(speaker.failure()) + "; ";
      }
      (void)asked(); Line(step).count("good", good).number("defaultMsMean", sum / std::max(1.0, number)).number("defaultMsMost", slowest).number("goneMsMost", slowestGone).count("handlesBefore", before).count("handlesAfterThree", after).count("handlesAfter", handles()).text("bad", bad).say(good == int(number));
    }
    // A process that has the speaker plugged in dies without a word: Windows must lose the speaker by itself.
    else if (name == "crash") {
      speaker.unplug(); Child child(std::wstring(L"--hold") + (any ? L" --any-windows" : L"")); const bool heard = child.born && until([&] { return defaultOutput().ours(); }, 60000); Sleep(2000); const size_t ports = usb::vhciPorts().size();
      child.end(); const auto from = Clock::now();
      const bool gone = until([&] { return !defaultOutput().ours() && usb::vhciPorts().empty(); }, 30000); Line(step).truth("heard", heard).count("portsBefore", int64_t(ports)).truth("gone", gone).number("goneMs", msSince(from)).count("portsAfter", int64_t(usb::vhciPorts().size())).say(heard && gone);
    }
    else if (name == "sleep") Sleep(DWORD(number));
    else if (name == "run") { const int code = std::system(rest.c_str()); Line("run").text("command", rest).count("exit", code).say(true); }
    else { Line(step).text("error", "unknown step").say(false); }
  }
  speaker.unplug(); CoUninitialize(); WSACleanup(); return Line::all() ? 0 : 1;
}
