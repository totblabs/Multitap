// The USB channel of a closing window (windows/runner/usb_capture.cpp), with a
// fake device API in place of UsbDk. Every window of the app runs on one thread,
// so closing one must not wait for a long USB job: the "did it come back" check
// (up to 10 s) ends when the window closes, and jobs that have not started do
// not run (they are answered as failed). Every captured device is still given
// back to Windows before the window is gone. The wait for the UsbDk installer
// ends the same way, checked with a real process (this test started again).
#include "usb_capture.h"
#include "usb_capture_core.h"

#include <windows.h>
#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

using namespace multitap;
using V = flutter::EncodableValue;
using M = flutter::EncodableMap;
using L = flutter::EncodableList;

namespace {
int checks = 0;
void require(bool ok, const char* what) {
  ++checks;
  if (!ok) throw std::runtime_error(what);
}

struct Counts { std::atomic<int> devices{0}, returned{0}, starts{0}, stops{0}; };
Counts counts;

class FakeApi final : public usb::Api {
 public:
  bool Devices(std::vector<usb::DeviceInfo>& out) override {
    ++counts.devices;
    usb::DeviceInfo device;
    device.deviceId = L"USB\\VID_0781&PID_5567"; device.instanceId = L"A1B2"; device.speed = 3;
    const uint8_t descriptor[18] = {18, 1, 0, 2, 0, 0, 0, 64, 0x81, 0x07, 0x67, 0x55, 0, 1, 0, 0, 0, 1};
    std::memcpy(device.descriptor, descriptor, 18);
    out = {device};
    return true;
  }
  bool ConfigDescriptor(const usb::DeviceInfo&, unsigned index, std::vector<uint8_t>& out) override {
    if (index) return false;
    out = {9, 2, 18, 0, 1, 1, 0, 0x80, 50, 9, 4, 0, 0, 0, 8, 6, 0x50, 0};
    return true;
  }
  void* Start(const usb::DeviceInfo&, DWORD& error) override { ++counts.starts; error = 0; return reinterpret_cast<void*>(0x1234); }
  void Stop(void*) override { ++counts.stops; }
  DWORD Transfer(void*, uint8_t, int, std::vector<uint8_t>&, uint32_t&, size_t&, int64_t) override { return ERROR_GEN_FAILURE; }
  bool Abort(void*, uint8_t) override { return true; }
  bool Reset(void*, uint8_t) override { return true; }
  bool SetAltSetting(void*, unsigned, unsigned) override { return true; }
  // Windows never takes the device back: the check waits its full time.
  int Returned(const usb::DeviceInfo&, bool, uint32_t& why) override { ++counts.returned; why = usb::kBackNotStarted; return 0; }
};

struct Answer { bool done = false, ok = false; std::string code; V value; };
class Recorder final : public flutter::MethodResult<V> {
 public:
  explicit Recorder(std::shared_ptr<Answer> answer) : answer_(std::move(answer)) {}
 protected:
  void SuccessInternal(const V* value) override { answer_->done = true; answer_->ok = true; if (value) answer_->value = *value; }
  void ErrorInternal(const std::string& code, const std::string&, const V*) override { answer_->done = true; answer_->code = code; }
  void NotImplementedInternal() override { answer_->done = true; answer_->code = "not_implemented"; }
 private:
  std::shared_ptr<Answer> answer_;
};

std::shared_ptr<Answer> Send(UsbCaptureChannel& channel, const std::string& method, M arguments = {}) {
  auto answer = std::make_shared<Answer>();
  channel.Enqueue(flutter::MethodCall<V>(method, std::make_unique<V>(std::move(arguments))), std::make_unique<Recorder>(answer));
  return answer;
}

// The window's message loop until [answer] came (or 5 s).
bool Pump(UsbCaptureChannel& channel, const std::shared_ptr<Answer>& answer) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!answer->done && std::chrono::steady_clock::now() < end) {
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      if (message.message == UsbCaptureChannel::completed_message) channel.Complete();
      else DispatchMessageW(&message);
    }
    if (!answer->done) Sleep(5);
  }
  return answer->done;
}

long long MillisecondsSince(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
}

void closingDoesNotWait() {
  HWND window = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
  require(window != nullptr, "No message window");
  UsbCaptureChannel::test_api = [] { return std::unique_ptr<usb::Api>(std::make_unique<FakeApi>()); };
  auto channel = std::make_unique<UsbCaptureChannel>(window);
  auto listed = Send(*channel, "list");
  require(Pump(*channel, listed) && listed->ok, "The list was not answered");
  const auto* items = std::get_if<L>(&listed->value);
  require(items && items->size() == 1, "The fake device was not listed");
  const auto& item = std::get<M>(items->at(0));
  const std::string id = std::get<std::string>(item.at(V("id")));
  auto captured = Send(*channel, "capture", M{{V("id"), V(id)}});
  require(Pump(*channel, captured) && captured->ok && counts.starts == 1, "The fake device was not captured");

  // The "did it come back" check (10 s: Windows never takes this device back), and a listing behind it.
  auto returned = Send(*channel, "returned", M{{V("id"), V(id)}, {V("storage"), V(false)}});
  const auto asked = std::chrono::steady_clock::now();
  while (counts.returned == 0 && MillisecondsSince(asked) < 5000) Sleep(5);
  require(counts.returned > 0, "The return check did not start");
  auto queued = Send(*channel, "list");
  const int listings = counts.devices;

  const auto closing = std::chrono::steady_clock::now();
  channel->Shutdown();
  const auto waited = MillisecondsSince(closing);
  std::cout << "closing waited " << waited << " ms\n";
  require(waited < 1500, "Closing the window waited for the return check");
  require(counts.stops == 1, "The captured device was not given back while the window closed");
  require(counts.devices == listings, "A job that had not started when the window closed ran");
  require(queued->done && !queued->ok, "A job that never ran was not answered");
  channel.reset();
  UsbCaptureChannel::test_api = nullptr;
  DestroyWindow(window);
}
PROCESS_INFORMATION Spawn(const wchar_t* argument) {
  wchar_t path[MAX_PATH]{};
  require(GetModuleFileNameW(nullptr, path, MAX_PATH) > 0, "No path of this test");
  std::wstring command = L"\"" + std::wstring(path) + L"\" " + argument;
  STARTUPINFOW startup{}; startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  require(CreateProcessW(path, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process) != FALSE, "The stand-in installer did not start");
  CloseHandle(process.hThread);
  return process;
}

void installerWait() {
  HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  DWORD code = 0;
  // Ended: its exit code (3010, a restart is needed), with or without a stop event.
  auto quick = Spawn(L"--exit");
  require(WaitForInstaller(quick.hProcess, stop, 30000, code) && code == 3010, "An installer that ended was not seen with its code");
  CloseHandle(quick.hProcess);
  quick = Spawn(L"--exit"); code = 0;
  require(WaitForInstaller(quick.hProcess, nullptr, 30000, code) && code == 3010, "Without a stop event the installer was not waited for");
  CloseHandle(quick.hProcess);
  // Still running: not ended within the time, nor once the window closes (it goes on by itself).
  auto slow = Spawn(L"--sleep");
  require(!WaitForInstaller(slow.hProcess, stop, 200, code), "An installer still running was seen as ended");
  std::thread closing([stop] { Sleep(150); SetEvent(stop); });
  const auto asked = std::chrono::steady_clock::now();
  const bool ended = WaitForInstaller(slow.hProcess, stop, 60000, code);
  const auto waited = MillisecondsSince(asked);
  closing.join();
  require(!ended && waited < 2000, "The installer wait went on after the window closed");
  require(WaitForSingleObject(slow.hProcess, 0) == WAIT_TIMEOUT, "The installer was stopped with the wait");
  TerminateProcess(slow.hProcess, 0); WaitForSingleObject(slow.hProcess, 5000); CloseHandle(slow.hProcess);
  CloseHandle(stop);
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
  // The stand-in installer.
  if (argc > 1 && std::wstring(argv[1]) == L"--sleep") { Sleep(20000); return 0; }
  if (argc > 1 && std::wstring(argv[1]) == L"--exit") return 3010;
  try {
    closingDoesNotWait();
    installerWait();
    std::cout << "Multitap USB channel close regression passed (" << checks << " checks)\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "usb channel failed: " << error.what() << " (after " << checks << " checks)\n";
    return 1;
  }
}
