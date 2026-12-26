#pragma once
#include <windows.h>
#include <cstdlib>
// How the service's process ends. Windows lets the dispatcher return on the main thread the moment serviceMain says
// SERVICE_STOPPED, while serviceMain still lets go of what it held: threads that finish a last reading, the display's
// owner, handles. An ordinary return from main destroys this program's global objects (records, routes, queues) under
// them; a Host died that way behind its last word (c0000374 and c0000005 in ntdll, seen three times by 2026-12-26). So the
// main thread waits for serviceMain, not for long, and then ends the process without destroying anything: what is
// left belongs to Windows, and everything that has to outlive the process was put away before "stopped" was said.
namespace host {
class ServiceEnd {
 public:
  ServiceEnd() noexcept : left_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
  ~ServiceEnd() { if (left_) CloseHandle(left_); }
  ServiceEnd(const ServiceEnd&) = delete; ServiceEnd& operator=(const ServiceEnd&) = delete;
  // The first object of serviceMain, so the last one it lets go of.
  class Main {
   public:
    explicit Main(ServiceEnd& end) noexcept : end_(end) {}
    ~Main() { if (end_.left_) SetEvent(end_.left_); }
    Main(const Main&) = delete; Main& operator=(const Main&) = delete;
   private: ServiceEnd& end_;
  };
  [[noreturn]] void process(DWORD waitMs) noexcept { if (left_) WaitForSingleObject(left_, waitMs); std::_Exit(0); }
 private:
  HANDLE left_;
};
inline ServiceEnd serviceEnd;
// Its last reading of the graphics card can take seconds: nobody waits for that.
inline constexpr DWORD serviceEndWaitMs = 1500;
}
