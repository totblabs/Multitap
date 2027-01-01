#pragma once
// hostAction 286 (windows-stop-v1): why Windows stopped without shutting down. Every 275 record with cause 3
// (process_exit_record.hpp) only says that it did. Windows itself writes down more at its next start (System log,
// Kernel-Power 41): the code of a blue screen, or none when it froze, was reset or lost power. The graphics card and
// its driver go with it, because a driver is what most often stops a whole desktop, and the server keeps the stops
// of all desktops side by side (server/src/host-diagnostics.mjs, 180 days). No record when Windows wrote down this
// start and no such stop: the service had been ended earlier and Windows shut down properly. One record per stop:
//   stage 1, cause  1 a blue screen (`win32` its code), 2 Windows recorded the stop and no code, 0 could not be told
//   runSeconds      as in the 275 record
//   graphicsVendor, graphicsDevice   PCI numbers of the graphics card, NVIDIA before AMD before Intel, absent without one
//   graphicsDriver  the last two parts of its driver version, 15.3941 as 153941
// No text, path or name is recorded.
#include "operational_log.hpp"
#include <setupapi.h>
#include <winevt.h>
#include <atomic>
#include <chrono>
#include <functional>
#include <optional>
#include <thread>
#include <vector>
#pragma comment(lib, "wevtapi.lib")
#pragma comment(lib, "setupapi.lib")

namespace host {
inline constexpr uint32_t windowsStopAction = 286;
// Kernel-Power 41 (`start` false), or Kernel-General 12: Windows started (true). FILETIME.
struct WindowsStopEvent { uint64_t utc = 0; uint32_t bugcheck = 0; bool start = false; };
struct WindowsStopReason { uint32_t cause = 0, bugcheck = 0; };
struct GraphicsCard { uint32_t vendor = 0, device = 0, driver = 0; };
// The event Windows wrote at this boot about the one before. `events`: newest first. An older one belongs to an
// earlier stop; the clock may be set during a boot, so two minutes before it count as well.
inline bool windowsEventOfThisBoot(const WindowsStopEvent& event, uint64_t bootUtc) { return event.utc + 120ull * 10000000ull >= bootUtc; }
inline std::optional<WindowsStopReason> windowsStopReason(const std::vector<WindowsStopEvent>& events, uint64_t bootUtc) {
  for (const auto& event : events) if (!event.start && windowsEventOfThisBoot(event, bootUtc)) return WindowsStopReason{event.bugcheck ? 1u : 2u, event.bugcheck};
  return std::nullopt;
}
// Windows wrote down this start and no stop before it. (A clock that was set far during the boot hides both.)
inline bool windowsShutDownProperly(const std::vector<WindowsStopEvent>& events, uint64_t bootUtc) {
  return !windowsStopReason(events, bootUtc) && std::any_of(events.begin(), events.end(), [&](const auto& event) { return event.start && windowsEventOfThisBoot(event, bootUtc); });
}
struct EvtOwned { EVT_HANDLE value = nullptr; ~EvtOwned() { if (value) EvtClose(value); } };
// What a render context picks out of one event. The texts lie behind the values, in the same storage.
struct EventValues {
  std::vector<EVT_VARIANT> storage; size_t count = 0;
  size_t size() const { return count; }
  const EVT_VARIANT& operator[](size_t n) const { return storage[n]; }
  auto begin() const { return storage.begin(); }
  auto end() const { return storage.begin() + ptrdiff_t(count); }
};
inline std::optional<EventValues> renderEventValues(EVT_HANDLE context, EVT_HANDLE event) {
  DWORD used = 0, count = 0; EvtRender(context, event, EvtRenderEventValues, 0, nullptr, &used, &count);
  if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || used > 1 << 16) return std::nullopt;
  EventValues values; values.storage.resize(used / sizeof(EVT_VARIANT) + 1);
  if (!EvtRender(context, event, EvtRenderEventValues, DWORD(values.storage.size() * sizeof(EVT_VARIANT)), values.storage.data(), &used, &count) || count > values.storage.size()) return std::nullopt;
  values.count = count; return values;
}
// The newest of both events, back to the first of the boot at `bootUtc`: Windows writes 41 a few seconds after 12, so
// nothing older says more about this boot, and the rest of the log (slow on a busy disk) is not searched. Without
// `bootUtc` the newest `most`. nullopt: the log cannot be read (yet).
inline std::optional<std::vector<WindowsStopEvent>> readWindowsStopEvents(uint64_t bootUtc = UINT64_MAX, size_t most = 8) {
  const EvtOwned found{EvtQuery(nullptr, L"System", L"*[System[(Provider[@Name='Microsoft-Windows-Kernel-Power'] and (EventID=41)) or (Provider[@Name='Microsoft-Windows-Kernel-General'] and (EventID=12))]]", EvtQueryChannelPath | EvtQueryReverseDirection)};
  const wchar_t* paths[]{L"Event/System/TimeCreated/@SystemTime", L"Event/EventData/Data[@Name='BugcheckCode']", L"Event/System/EventID"};
  const EvtOwned context{EvtCreateRenderContext(DWORD(std::size(paths)), paths, EvtRenderContextValues)};
  if (!found.value || !context.value) return std::nullopt;
  std::vector<WindowsStopEvent> events;
  while (events.size() < most) {
    EvtOwned event; DWORD returned = 0;
    if (!EvtNext(found.value, 1, &event.value, 2000, 0, &returned) || returned != 1) { if (events.empty() && GetLastError() != ERROR_NO_MORE_ITEMS) return std::nullopt; break; }
    const auto rendered = renderEventValues(context.value, event.value); if (!rendered || rendered->size() != std::size(paths)) return std::nullopt;
    const auto& values = *rendered;
    if (values[0].Type != EvtVarTypeFileTime || values[2].Type != EvtVarTypeUInt16) continue;
    uint32_t code = 0;
    switch (values[1].Type) { case EvtVarTypeUInt32: case EvtVarTypeHexInt32: code = values[1].UInt32Val; break; case EvtVarTypeUInt64: case EvtVarTypeHexInt64: code = uint32_t(values[1].UInt64Val); break; default: break; }
    events.push_back({values[0].FileTimeVal, code, values[2].UInt16Val == 12});
    if (windowsEventOfThisBoot(events.back(), bootUtc)) break;
  }
  return events;
}
// "31.0.15.3941" as 153941; 0 for anything else.
inline uint32_t graphicsDriverNumber(const wchar_t* version) {
  unsigned a = 0, b = 0, c = 0, d = 0; return swscanf_s(version, L"%u.%u.%u.%u", &a, &b, &c, &d) == 4 && c < 100000 ? c * 10000u + std::min(d, 9999u) : 0;
}
// A device node of an NVIDIA, AMD or Intel card; none for the display of a virtual machine or Multitap's own.
inline std::optional<GraphicsCard> graphicsCardOf(const wchar_t* instance) {
  unsigned vendor = 0, device = 0;
  if (swscanf_s(instance, L"PCI\\VEN_%4x&DEV_%4x", &vendor, &device) != 2 || (vendor != 0x10de && vendor != 0x1002 && vendor != 0x8086)) return std::nullopt;
  return GraphicsCard{vendor, device, 0};
}
// A PC may have the processor's own graphics beside a card: the card is the one that draws.
inline int graphicsRank(const std::optional<GraphicsCard>& card) { return !card ? 3 : card->vendor == 0x10de ? 0 : card->vendor == 0x1002 ? 1 : 2; }
// The one Windows has now. Read from the device tree and never from the card: asking DXGI for the version of the
// driver loads the driver's own library into this service.
inline std::optional<GraphicsCard> readGraphicsCard() {
  constexpr GUID display{0x4d36e968, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};
  const HDEVINFO nodes = SetupDiGetClassDevsW(&display, nullptr, nullptr, DIGCF_PRESENT); if (nodes == INVALID_HANDLE_VALUE) return std::nullopt;
  std::optional<GraphicsCard> card;
  for (DWORD n = 0; n < 64; ++n) {
    SP_DEVINFO_DATA node{}; node.cbSize = sizeof(node); if (!SetupDiEnumDeviceInfo(nodes, n, &node)) break;
    wchar_t instance[512]{}; if (!SetupDiGetDeviceInstanceIdW(nodes, &node, instance, DWORD(std::size(instance)), nullptr)) continue;
    const auto here = graphicsCardOf(instance); if (graphicsRank(here) >= graphicsRank(card)) continue; card = here;
    const HKEY key = SetupDiOpenDevRegKey(nodes, &node, DICS_FLAG_GLOBAL, 0, DIREG_DRV, KEY_QUERY_VALUE); if (key == INVALID_HANDLE_VALUE) continue;
    wchar_t version[64]{}; DWORD bytes = sizeof(version);
    if (RegGetValueW(key, nullptr, L"DriverVersion", RRF_RT_REG_SZ, nullptr, version, &bytes) == ERROR_SUCCESS) card->driver = graphicsDriverNumber(version);
    RegCloseKey(key);
  }
  SetupDiDestroyDeviceInfoList(nodes); return card;
}
template <class Sink> void emitWindowsStop(const WindowsStopReason& reason, uint64_t runSeconds, const std::optional<GraphicsCard>& card, Sink&& sink) noexcept {
  using Values = std::initializer_list<std::pair<const char*, int64_t>>;
  const auto run = int64_t(std::min<uint64_t>(runSeconds, 4294967295ull)); const GraphicsCard none{}; const auto& one = card ? *card : none;
  try {
    if (card) sink(Values{{"action", windowsStopAction}, {"stage", 1}, {"cause", reason.cause}, {"win32", reason.bugcheck}, {"runSeconds", run}, {"graphicsVendor", one.vendor}, {"graphicsDevice", one.device}, {"graphicsDriver", one.driver}, {"ok", false}});
    else sink(Values{{"action", windowsStopAction}, {"stage", 1}, {"cause", reason.cause}, {"win32", reason.bugcheck}, {"runSeconds", run}, {"ok", false}});
  } catch (...) {}
}
// Windows may write its event after this service starts, so it is looked for on a thread of its own, every five
// seconds for up to three minutes. The service joins this thread before it says that it stopped.
class WindowsStopReporter {
 public:
  using Events = std::function<std::optional<std::vector<WindowsStopEvent>>()>;
  using Emit = std::function<void(const WindowsStopReason&)>;
  WindowsStopReporter(uint64_t bootUtc, Events events, Emit emit, std::chrono::milliseconds every = std::chrono::seconds(5), int tries = 36)
      : stop_(CreateEventW(nullptr, TRUE, FALSE, nullptr)), thread_([this, bootUtc, events = std::move(events), emit = std::move(emit), every, tries] {
          std::optional<WindowsStopReason> reason; bool proper = false;
          for (int n = 0; n < tries && !reason; ++n) {
            if (n && (!stop_ || WaitForSingleObject(stop_, DWORD(every.count())) == WAIT_OBJECT_0)) break;
            try { if (const auto seen = events()) { reason = windowsStopReason(*seen, bootUtc); proper = windowsShutDownProperly(*seen, bootUtc); } } catch (...) {}
          }
          if (!proper) try { emit(reason.value_or(WindowsStopReason{})); } catch (...) {}
        }) {}
  ~WindowsStopReporter() { if (stop_) SetEvent(stop_); if (thread_.joinable()) thread_.join(); if (stop_) CloseHandle(stop_); }
  WindowsStopReporter(const WindowsStopReporter&) = delete; WindowsStopReporter& operator=(const WindowsStopReporter&) = delete;
 private:
  HANDLE stop_; std::thread thread_;
};
}
