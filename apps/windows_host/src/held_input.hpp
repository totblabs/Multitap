#pragma once
// pointer-hold-v1 (docs/remote-session-protocol.md "Held pointer"): the messages between the client, the service and its
// SYSTEM injector (system_input.hpp), which runs HeldPointer (held_pointer.hpp).
//
//   client -> service     {"type":"pointer.hold","on":bool}
//   service -> injector   {"type":"system.hold","on":bool,"device":bool}, on the injector's input pipe
//                         {"type":"system.finger"}: a finger is used that the stream's worker has (HeldPointer::finger)
//   injector -> service   records of 64 bytes, on a pipe of their own: a report for the Host's USB mouse (only the service
//                         has that device), how the pointer stands, and at the end counts, also of each window in front
//   service -> client     {"type":"pointer.held", ...}: how the pointer stands, in shares of the picture
//
// The client's input itself goes the way it always goes (system_input.hpp). The stream's worker, a process of the user's,
// takes no part in any of this.
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>

#include "held_pointer.hpp"
#include "json_object.hpp"
#include "remote_pointer.hpp"

namespace host::held {

inline constexpr const char* pointerHoldProtocol = "pointer-hold-v1";
inline constexpr char clientHold[] = "pointer.hold";
inline constexpr char injectorHold[] = "system.hold";
inline constexpr char injectorFinger[] = "system.finger";

// session.start of an ordinary stream whose broker granted it. It stands on two others: the client draws the cursor
// (cursor-v1), and movement goes on where a game takes no place (relative-mouse-v1).
inline bool pointerHoldSessionRequested(const Json& start) {
  return relativeMouseSessionRequested(start) && start.get("cursorProtocol").string() == "cursor-v1" &&
         start.get("pointerHoldProtocol").string() == pointerHoldProtocol;
}
namespace detail {
inline bool only(const Json& message, std::initializer_list<const char*> keys) {
  const auto* fields = std::get_if<Json::Object>(&message.value);
  if (!fields) return false;
  for (const auto& field : *fields) {
    bool known = false;
    for (const char* key : keys) known = known || field.first == key;
    if (!known) return false;
  }
  return true;
}
}  // namespace detail
// {"type":"pointer.hold","on":bool[,"sessionId":...]}; nothing else.
inline std::optional<bool> pointerHoldRequest(const Json& message) {
  if (message.get("type").string() != clientHold || !detail::only(message, {"type", "on", "sessionId"})) return std::nullopt;
  const auto* on = std::get_if<bool>(&message.get("on").value);
  if (!on) return std::nullopt;
  return *on;
}

struct HoldMessage { bool on = false, device = false; };
inline std::string holdJson(const HoldMessage& hold) {
  return std::string("{\"type\":\"") + injectorHold + "\",\"on\":" + (hold.on ? "true" : "false") + ",\"device\":" + (hold.device ? "true" : "false") + '}';
}
inline std::string fingerJson() { return std::string("{\"type\":\"") + injectorFinger + "\"}"; }
inline std::optional<HoldMessage> parseHold(const Json& message) {
  const auto* on = std::get_if<bool>(&message.get("on").value);
  const auto* device = std::get_if<bool>(&message.get("device").value);
  if (message.get("type").string() != injectorHold || !on || !device) return std::nullopt;
  return HoldMessage{*on, *device};
}

// The buttons of a report, the first bit first.
inline constexpr const char* buttonNames[] = {"left", "right", "middle", "x1", "x2"};
// The client's input as HeldPointer takes it. `area`: the stream's rectangle on the desktop. nullopt: not the pointer's, or
// malformed (the same rules as for an injected one, remote_pointer.hpp).
inline std::optional<Event> heldEvent(const Json& message, const RECT& area, const RemotePointerBounds& bounds) {
  const auto kind = message.get("event").string();
  if (kind != "move" && kind != "moveRelative" && kind != "button" && kind != "wheel") return std::nullopt;
  if (!planRemotePointerInput(message, area, bounds)) return std::nullopt;
  const auto number = [&](const char* name) { return message.get(name).number(0); };
  Event event;
  if (kind == "moveRelative") {
    event.kind = Event::Kind::relative;
    event.dx = int32_t(number("dx")); event.dy = int32_t(number("dy"));
    return event;
  }
  if (const auto* fields = std::get_if<Json::Object>(&message.value); fields->contains("x"))
    event.place = Spot{int32_t(std::lround(area.left + number("x") * double(area.right - area.left - 1))), int32_t(std::lround(area.top + number("y") * double(area.bottom - area.top - 1)))};
  if (kind == "button") {
    event.kind = Event::Kind::button;
    const auto button = message.get("button").string();
    event.button = 1;
    for (const char* name : buttonNames) { if (button == name) break; event.button = uint8_t(event.button << 1); }
    event.down = message.get("down").boolean();
  } else if (kind == "wheel") {
    event.kind = Event::Kind::wheel;
    event.delta = int32_t(number("delta")); event.horizontal = message.get("horizontal").boolean();
  }
  return event;
}
// The same input without its place: it goes where the pointer is.
inline Json withoutPlace(Json message) {
  if (auto* fields = std::get_if<Json::Object>(&message.value)) { fields->erase("x"); fields->erase("y"); }
  return message;
}

// How the pointer stands, for the client: its place and its room as shares of the picture (0..1).
struct Standing {
  bool movement = false, device = false;
  double x = 0, y = 0, left = 0, top = 0, right = 1, bottom = 1;
};
inline Standing standing(const Told& told, const RECT& area, bool device) {
  const auto share = [](int64_t value, int64_t from, int64_t to) { return to - from < 2 ? 0.0 : std::clamp(double(value - from) / double(to - 1 - from), 0.0, 1.0); };
  Standing out;
  out.movement = told.movement; out.device = device;
  out.x = share(told.at.x, area.left, area.right); out.y = share(told.at.y, area.top, area.bottom);
  if (told.room.valid()) {
    out.left = share(told.room.left, area.left, area.right); out.right = share(int64_t(told.room.right) - 1, area.left, area.right);
    out.top = share(told.room.top, area.top, area.bottom); out.bottom = share(int64_t(told.room.bottom) - 1, area.top, area.bottom);
  }
  // A room beside the picture is none of the picture's.
  if (!(out.right > out.left) || !(out.bottom > out.top)) { out.left = out.top = 0; out.right = out.bottom = 1; }
  return out;
}
inline std::string pointerHeldJson(const std::string& session, const Standing& value) {
  const auto share = [](double number) { char text[24]; std::snprintf(text, sizeof(text), "%.6f", number); return std::string(text); };
  return "{\"type\":\"pointer.held\",\"sessionId\":" + jsonQuote(session) + ",\"device\":" + (value.device ? "true" : "false") + ",\"movement\":" + (value.movement ? "true" : "false") +
         ",\"x\":" + share(value.x) + ",\"y\":" + share(value.y) + ",\"left\":" + share(value.left) + ",\"top\":" + share(value.top) +
         ",\"right\":" + share(value.right) + ",\"bottom\":" + share(value.bottom) + '}';
}

// ---- the injector's records --------------------------------------------------
inline constexpr size_t recordBytes = 64;
using RecordBytes = std::array<uint8_t, recordBytes>;
struct Record {
  enum class Kind : uint8_t { report = 1, standing = 2, counts = 3, stay = 4 };
  Kind kind = Kind::report;
  std::array<uint8_t, 7> report{};
  bool whole = false, alone = false;  // the report's
  Standing standing;
  Counts counts;
  Stay stay;                          // all but its window, and whole numbers
};
inline constexpr uint32_t recordMost = 0xffffff;  // what the service can record of a number (24 bits)
using StayNumbers = std::array<uint32_t, Stay::numbers>;
static_assert(sizeof(double) * 6 + 16 == recordBytes && sizeof(Counts) == 10 * sizeof(uint32_t) && sizeof(Counts) <= 48 && sizeof(StayNumbers) == 48);
inline RecordBytes packed(const Report& report) {
  RecordBytes out{};
  out[0] = uint8_t(Record::Kind::report);
  const auto bytes = reportBytes(report);
  std::copy(bytes.begin(), bytes.end(), out.begin() + 1);
  out[8] = uint8_t((report.whole ? 1 : 0) + (report.alone ? 2 : 0));
  return out;
}
inline RecordBytes packed(const Standing& value) {
  RecordBytes out{};
  out[0] = uint8_t(Record::Kind::standing); out[1] = value.movement; out[2] = value.device;
  const double shares[6] = {value.x, value.y, value.left, value.top, value.right, value.bottom};
  std::memcpy(out.data() + 16, shares, sizeof(shares));
  return out;
}
inline RecordBytes packed(const Counts& counts) {
  RecordBytes out{};
  out[0] = uint8_t(Record::Kind::counts);
  std::memcpy(out.data() + 16, &counts, sizeof(counts));
  return out;
}
inline RecordBytes packed(const Stay& stay) {
  RecordBytes out{};
  out[0] = uint8_t(Record::Kind::stay); out[1] = stay.full; out[2] = stay.speed; out[3] = stay.why;
  StayNumbers numbers{};
  for (size_t i = 0; i < numbers.size(); ++i) numbers[i] = uint32_t(std::clamp(stay.of[i], 0.0, double(recordMost)));
  std::memcpy(out.data() + 16, numbers.data(), sizeof(numbers));
  return out;
}
inline std::optional<Record> unpacked(const uint8_t* bytes) {
  Record out;
  if (bytes[0] < 1 || bytes[0] > 4) return std::nullopt;
  out.kind = Record::Kind(bytes[0]);
  if (out.kind == Record::Kind::report) { std::copy(bytes + 1, bytes + 8, out.report.begin()); out.whole = (bytes[8] & 1) != 0; out.alone = (bytes[8] & 2) != 0; }
  else if (out.kind == Record::Kind::counts) std::memcpy(&out.counts, bytes + 16, sizeof(out.counts));
  else if (out.kind == Record::Kind::stay) {
    StayNumbers numbers;
    std::memcpy(numbers.data(), bytes + 16, sizeof(numbers));
    out.stay.full = bytes[1] != 0; out.stay.speed = bytes[2]; out.stay.why = bytes[3];
    std::copy(numbers.begin(), numbers.end(), out.stay.of.begin());
  }
  else {
    double shares[6];
    std::memcpy(shares, bytes + 16, sizeof(shares));
    for (const double share : shares) if (!(share >= 0 && share <= 1)) return std::nullopt;
    out.standing = {bytes[1] != 0, bytes[2] != 0, shares[0], shares[1], shares[2], shares[3], shares[4], shares[5]};
  }
  return out;
}

}  // namespace host::held
