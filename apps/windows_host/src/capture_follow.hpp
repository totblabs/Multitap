#pragma once
#include "capture_selection.hpp"
#include "layout_keep.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
namespace host {
// An application changed the display mode of the stream's own virtual output
// (League of Legends switches it to another resolution for exclusive
// fullscreen, and back when it leaves): the capture follows the output instead
// of ending the stream. Field evidence (a test PC): the
// capture thread failed at the topology check (hostAction 200 stage 206) or at
// the new WGC frame size (207 error 2), and the stream froze until timeouts.
//
// The stream keeps the size it announced (stream.info): the relay accepts a
// same-epoch stream.info only with the announced source size, and the client
// lays the picture out at that size. The followed output is scaled into the
// unchanged picture, input maps onto the output's new rectangle, and cursor
// positions are scaled into the announced size (cursor::logicalPosition).
// Nothing here changes a display: the mode stays whatever the application set. Windows laying its displays out again by
// itself is no such change: there the stream's own layout is put back first (layout_keep.hpp, ownedOutputsPlace).
inline constexpr std::chrono::milliseconds captureFollowSettle{8000};  // the output must settle within this, or the stream fails as before
inline constexpr std::chrono::milliseconds captureFollowGap{1000};     // at most one capture rebuild per second (a game may flip modes)
inline constexpr std::chrono::milliseconds captureFollowStep{100};     // between two observations of the output
// The owned output now: the stream's single selected monitor (same GDI name and
// device identity) at its current bounds, which its current display mode
// (`mode`, from EnumDisplaySettingsEx) agrees with, and still the only display
// in that rectangle. nullopt while Windows is between modes, or when the
// output is gone or replaced (no follow: the stream fails as before).
inline std::optional<RECT> followedOwnedOutput(const CaptureMonitor& selected, const std::vector<CaptureMonitor>& observed, const std::optional<RECT>& mode) {
  if (!mode || selected.name.empty() || selected.identity.empty()) return std::nullopt;
  const CaptureMonitor* found = nullptr; size_t matches = 0;
  for (const auto& monitor : observed) if (monitor.name == selected.name && monitor.identity == selected.identity) { found = &monitor; ++matches; }
  if (matches != 1 || !sameRect(found->bounds, *mode)) return std::nullopt;
  CaptureSelection next; next.bounds = found->bounds; next.monitors.push_back({selected.name, selected.identity, found->bounds, found->primary});
  try { validateCaptureSelection(next, observed); } catch (...) { return std::nullopt; }
  return found->bounds;
}
// The display adapter of a monitor: the identity up to its registry key, which counts the adapter's own outputs.
inline std::wstring_view captureAdapter(const CaptureMonitor& monitor) { return std::wstring_view(monitor.identity).substr(0, monitor.identity.find(L'|')); }
// layout-keep-v1 (layout_keep.hpp): where the stream's outputs are. Their place is taken when one of them is not among the
// monitors, when none of them is the primary any more (which of two is, the person may choose), or when a display the
// stream did not select lies over one. An application's own mode change leaves every output in its place, at another size.
// `beside`: another display is on, not one more output of the stream's own adapter.
inline OwnedPlace ownedOutputsPlace(const std::vector<CaptureMonitor>& selected, const std::vector<CaptureMonitor>& observed) {
  const auto same = [](const CaptureMonitor& a, const CaptureMonitor& b) { return a.name == b.name && a.identity == b.identity; };
  const auto chosen = [&](const CaptureMonitor& monitor) { return std::any_of(selected.begin(), selected.end(), [&](const auto& own) { return same(monitor, own); }); };
  bool origin = false, primary = false;
  for (const auto& own : selected) {
    const auto found = std::find_if(observed.begin(), observed.end(), [&](const auto& monitor) { return same(monitor, own); });
    if (found == observed.end()) return OwnedPlace::taken;
    origin = origin || (!own.bounds.left && !own.bounds.top); primary = primary || found->primary;
    for (const auto& monitor : observed) if (intersects(monitor.bounds, found->bounds) && !chosen(monitor)) return OwnedPlace::taken;
  }
  if (origin && !primary) return OwnedPlace::taken;
  for (const auto& monitor : observed)
    if (!chosen(monitor) && std::none_of(selected.begin(), selected.end(), [&](const auto& own) { return captureAdapter(own) == captureAdapter(monitor); })) return OwnedPlace::beside;
  return OwnedPlace::held;
}
// What a topology check says of a display beside the stream's outputs; it has the layout put back and never ends a stream.
inline constexpr const char* displayBesideCapture = "Another display is on beside the stream's outputs";
// What a capture says when it may work again on the same output: a WGC error (its item closes while Windows changes a mode), its
// device gone with a driver reset (media.hpp requireCaptureDevice says it in the same words), or no
// picture of the display within a second (a graphics driver still busy with the change). Until Host 1.1.107 the last two
// ended the stream, also right after a resize.
inline bool captureMayFollow(std::string_view what) {
  return what.rfind("Windows capture failed (0x", 0) == 0 || what == "No initial virtual display frame";
}
// The worker's notice when its capture ends with an error. Before its first
// stream.info a resize restart (and an initial viewport start) reports the
// failed resize, which the service still waits for. After it the service has
// completed the resize and drops a resize failure, so the stream itself is
// unavailable. Reported as a resize failure, every later failure of such a
// stream would be dropped: the picture freezes, nothing ends the session
// and the client gives up after 15 s (host_timeout; the service sees only its
// own pipe read time out, hostAction 260 cause 2, worker still running).
inline std::string captureFailureNotice(bool resized, bool announced, const std::string& epochFields, const std::string& session, const char* reason) {
  if (resized && !announced) return "{\"type\":\"stream.resize.failed\",\"reason\":\"resize_failed\"" + epochFields + '}';
  return "{\"type\":\"stream.unavailable\",\"sessionId\":" + jsonQuote(session) + ",\"reason\":" + jsonQuote(reason) + '}';
}
// Fixed record when a capture cannot follow its output after a topology change: hostAction 200 stage 250 (worker stage 50),
// error = what the last reading showed. Bits 0-3 the monitors seen (15 at most), 4 a monitor has the owned GDI name, 5 it has
// the owned identity too, 6 its rectangle is the device's current display mode, 7 that mode could be read, 8 another monitor
// intersects it, 9 the monitors could not be read, 10 the owned identity is on another GDI name, 11 the stream has more than one
// output or no device (no follow). Field evidence (a PC with its own monitor): the stream failed about 10 s after the client
// resized it, and the topology record (stage 206) could not tell which of these happened.
inline constexpr uint32_t captureTopologyRecordStage = 50;
inline uint32_t captureTopologyObservation(const CaptureMonitor& selected, const std::optional<std::vector<CaptureMonitor>>& observed, const std::optional<RECT>& mode, bool followable) noexcept {
  uint32_t value = followable ? 0u : 1u << 11;
  if (mode) value |= 1u << 7;
  if (!observed) return value | 1u << 9;
  value |= uint32_t(std::min<size_t>(observed->size(), 15));
  const CaptureMonitor* named = nullptr;
  for (const auto& monitor : *observed) {
    if (monitor.name == selected.name) { if (!named) named = &monitor; }
    else if (!selected.identity.empty() && monitor.identity == selected.identity) value |= 1u << 10;
  }
  if (named) {
    value |= 1u << 4;
    if (!selected.identity.empty() && named->identity == selected.identity) value |= 1u << 5;
    if (mode && sameRect(named->bounds, *mode)) value |= 1u << 6;
    for (const auto& monitor : *observed) if (&monitor != named && intersects(monitor.bounds, named->bounds)) { value |= 1u << 8; break; }
  }
  return value;
}
// Fixed record when a capture finds its graphics device gone: hostAction 200 stage 261 (worker stage 61), error = Windows' reason
// (DXGI_ERROR_DEVICE_REMOVED 0x887a0005, _HUNG 0x887a0006, _RESET 0x887a0007, _DRIVER_INTERNAL_ERROR 0x887a0020). The stream
// goes on on a new device, with its encoder opened anew (media.hpp withCaptureDevice, Encoder::renewDevice).
inline constexpr uint32_t captureDeviceLostStage = 61;
// The display mode's rectangle of a GDI device (ENUM_CURRENT_SETTINGS).
inline std::optional<RECT> currentDisplayModeRect(const std::wstring& device) {
  if (device.empty()) return std::nullopt;
  DEVMODEW mode{}; mode.dmSize = sizeof(mode);
  if (!EnumDisplaySettingsExW(device.c_str(), ENUM_CURRENT_SETTINGS, &mode, 0)) return std::nullopt;
  return RECT{mode.dmPosition.x, mode.dmPosition.y, LONG(int64_t(mode.dmPosition.x) + mode.dmPelsWidth), LONG(int64_t(mode.dmPosition.y) + mode.dmPelsHeight)};
}
// The same owned-output rectangles in two observations `step` apart (a mode
// change lands in several Windows steps), or nullopt at `deadline` or `stop`.
// Independent outputs observe all of them at once: Windows moves one output
// when the other changes its mode beside it.
inline std::optional<std::vector<RECT>> settledOwnedOutputs(const std::function<std::optional<std::vector<RECT>>()>& observe, const std::function<void(std::chrono::milliseconds)>& wait,
                                                            const std::function<std::chrono::steady_clock::time_point()>& now, std::chrono::steady_clock::time_point deadline,
                                                            const std::atomic<bool>& stop, std::chrono::milliseconds step = captureFollowStep) {
  std::optional<std::vector<RECT>> previous;
  while (!stop.load()) {
    auto current = observe();
    if (current && previous && std::equal(current->begin(), current->end(), previous->begin(), previous->end(), sameRect)) return current;
    previous = std::move(current);
    if (now() + step > deadline) return std::nullopt;
    wait(step);
  }
  return std::nullopt;
}
inline std::optional<RECT> settledOwnedOutput(const std::function<std::optional<RECT>()>& observe, const std::function<void(std::chrono::milliseconds)>& wait,
                                              const std::function<std::chrono::steady_clock::time_point()>& now, std::chrono::steady_clock::time_point deadline,
                                              const std::atomic<bool>& stop, std::chrono::milliseconds step = captureFollowStep) {
  const auto settled = settledOwnedOutputs([&]() -> std::optional<std::vector<RECT>> { const auto rect = observe(); if (!rect) return std::nullopt; return std::vector<RECT>{*rect}; }, wait, now, deadline, stop, step);
  if (!settled) return std::nullopt;
  return settled->front();
}
// Where a stream of one output that is just starting (a connection, or the restart after a resize) captures: the place its command
// says, or, when Windows laid the displays out again since that was confirmed, the same place once the layout is back
// (`look`), or where the output settles, which the running stream then follows. Independent outputs have settleTrackSources
// (track_source.hpp). nullopt: the stream stops. Throws what the first look found when the output does not settle.
inline std::optional<RECT> settleCaptureStart(const CaptureSelection& selected, const std::function<std::vector<CaptureMonitor>()>& observed, const std::function<std::optional<RECT>()>& mode,
                                              LayoutKeep::Look& look, const std::atomic<bool>& stop, std::chrono::milliseconds limit = captureFollowSettle) {
  using Clock = std::chrono::steady_clock;
  std::string reason;
  try { validateCaptureSelection(selected, observed()); return selected.bounds; } catch (const std::exception& error) { reason = error.what(); }
  if (selected.monitors.size() != 1) throw std::runtime_error(reason);
  const auto settled = settledOwnedOutput([&]() -> std::optional<RECT> {
      try { const auto monitors = observed(); if (look.hold(ownedOutputsPlace(selected.monitors, monitors))) return std::nullopt; return followedOwnedOutput(selected.monitors.front(), monitors, mode()); }
      catch (...) { return std::nullopt; }
    }, [](std::chrono::milliseconds step) { std::this_thread::sleep_for(step); }, [&] { return Clock::now() - look.asked(); }, Clock::now() + limit, stop);
  if (stop.load()) return std::nullopt;
  if (!settled) throw std::runtime_error(reason);
  return settled;
}
}
