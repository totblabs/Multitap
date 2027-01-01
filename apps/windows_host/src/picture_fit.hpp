#pragma once
// lock-stream-v1 (lock_stream.hpp): a display that lies in a picture of another shape, and the client's places in that picture as places on it.
// By itself, for the lock screen's helper and for the service's way to the injector (system_input.hpp).
#include <algorithm>
#include <cstdint>
#include <utility>

#include "json_object.hpp"

namespace host::lockstream {

// How a picture of one shape lies in another: as large as it fits, in the middle, bars beside it. Never stretched.
struct Fit { int x = 0, y = 0, width = 0, height = 0; };
inline Fit fit(int sourceWidth, int sourceHeight, int width, int height) {
  if (sourceWidth < 1 || sourceHeight < 1 || width < 1 || height < 1) return {};
  Fit to;
  if (int64_t(sourceWidth) * height >= int64_t(sourceHeight) * width) { to.width = width; to.height = std::clamp(int((int64_t(sourceHeight) * width + sourceWidth / 2) / sourceWidth), 1, height); }
  else { to.height = height; to.width = std::clamp(int((int64_t(sourceWidth) * height + sourceHeight / 2) / sourceHeight), 1, width); }
  to.x = (width - to.width) / 2; to.y = (height - to.height) / 2;
  return to;
}
// A place (0..1) in the whole picture as a place in what lies in it. On a bar: the nearest edge.
inline double within(double at, int size, int from, int length) {
  if (size < 2 || length < 2) return 0;
  return std::clamp((at * (size - 1) - from) / (length - 1), 0.0, 1.0);
}
// An input's places in the stream's picture (its own, and each finger's) as places on the display that lies in it.
inline Json onDisplay(Json event, const Fit& fit, int width, int height) {
  const auto place = [&](Json& of) {
    auto* fields = std::get_if<Json::Object>(&of.value);
    if (!fields) return;
    const auto one = [&](const char* key, int size, int from, int length) {
      const auto found = fields->find(key);
      if (found == fields->end()) return;
      if (const auto* at = std::get_if<double>(&found->second.value); at && *at >= 0 && *at <= 1) found->second = Json{within(*at, size, from, length)};
    };
    one("x", width, fit.x, fit.width);
    one("y", height, fit.y, fit.height);
  };
  place(event);
  if (auto* fields = std::get_if<Json::Object>(&event.value))
    if (const auto found = fields->find("contacts"); found != fields->end())
      if (auto* fingers = std::get_if<Json::Array>(&found->second.value)) for (auto& finger : *fingers) place(finger);
  return event;
}
}  // namespace host::lockstream
