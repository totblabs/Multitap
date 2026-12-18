#pragma once
// The Flutter channel `multitap/usb` (lib/data/native_usb.dart): this PC's USB
// devices for usb-v1. Device enumeration, capture and installation run on a
// worker; requests run on their own threads (usb_capture_core.h); every reply
// is completed on the UI thread through one posted message, like the clipboard.
// Each window has its own channel and engine; the channels of one process know
// each other, so a device held by another remote window is shown as such.
#include <flutter/encodable_value.h>
#include <flutter/method_channel.h>
#include <windows.h>
#include <functional>
#include <memory>
#include <string>

namespace multitap {
namespace usb { class Api; }
// The UsbDk installer that ships with every client (usbdk\UsbDk_1.0.22_x64.msi
// beside the executable), pinned: Red Hat, Inc., Apache-2.0. The same pin as
// third_party/usbdk/upstream.json, which the build reads
// (test/usbdk_installer_pin_test.dart).
struct UsbDkInstaller {
  static constexpr const char* sha256 = "91f6f695e1e13c656024e6d3b55620bf08d8835ef05ee0496935ba6bb62466a5";
  static constexpr unsigned long long size = 6348800;
  static constexpr const wchar_t* file = L"UsbDk_1.0.22_x64.msi";
};
// Verifies the pinned installer (size, SHA-256, Red Hat, Inc. signature) and
// runs it silently through msiexec; a fixed code on failure
// (usbdk_installer_missing when it is not there), "" on success.
// [directory] is where `usbdk\UsbDk_1.0.22_x64.msi` lives. Once [stop] (may be
// null) is set it no longer waits for msiexec, which goes on by itself.
std::string InstallUsbDk(const std::wstring& directory, HANDLE stop = nullptr);
// Waits up to [milliseconds] for [process] to end, or until [stop] (may be
// null) is set: true with its exit [code] when it ended.
bool WaitForInstaller(HANDLE process, HANDLE stop, DWORD milliseconds, DWORD& code);

class UsbCaptureChannel {
 public:
  static constexpr UINT completed_message = WM_APP + 192;
  explicit UsbCaptureChannel(HWND reply_window);
  ~UsbCaptureChannel();
  UsbCaptureChannel(const UsbCaptureChannel&) = delete;
  UsbCaptureChannel& operator=(const UsbCaptureChannel&) = delete;
  void Enqueue(const flutter::MethodCall<flutter::EncodableValue>& call,
      std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result);
  // On the UI thread when `completed_message` arrives.
  void Complete();
  // Called on the UI thread when a captured device left the bus.
  void SetGone(std::function<void(int64_t)> gone);
  // Called on the UI thread (coalesced) when a USB device, disk or volume arrived or left, while a session watches.
  void SetChanged(std::function<void()> changed);
  // Called on the UI thread when another window of this client asks for a
  // device this one holds (its 이 창으로 옮기기): the device id and that window's VM name.
  void SetHandOver(std::function<void(const std::string& id, const std::string& window)> handOver);
  // Gives every captured device back (window closing). Every window of the
  // app runs on one thread: jobs that have not started are answered as failed
  // and never run, and a long wait in the running one (the return check, the
  // installer) ends at once.
  void Shutdown();
  // Tests only: the device API each new engine gets in place of UsbDk's.
  static inline std::function<std::unique_ptr<usb::Api>()> test_api;
 private:
  struct State; std::shared_ptr<State> state_;
};
}  // namespace multitap
