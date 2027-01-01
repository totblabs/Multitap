#pragma once
// keep-unlocked-v1: "자동으로 잠그지 않기". While a person has it on, Windows does not lock this computer by itself: not when
// its display goes off, not when it wakes from sleep and not through a screen saver. It is for a PC nobody sits at, which is
// reached from outside: once locked it could not be reached at all. Off until somebody turns it on in Host settings.
//
// What Windows asks when it decides (read in winlogon.exe and SettingsHandlers_User.dll of Windows 11 26100 with Microsoft's
// symbols; the same two values are what Windows' own settings page writes for "안 함" / "Never"):
//   - the display goes off, on every kind of PC and with sleep held off too: nothing happens when the power plan's "sign in
//     on waking" (CONSOLELOCK, one value on mains and one on battery) is 0. Otherwise the user's DelayLockInterval says after
//     how many seconds: 0 at once, 0xFFFFFFFF never.
//   - the computer wakes from sleep: CONSOLELOCK alone.
//   - a screen saver of the person's own choice: the user's ScreenSaverIsSecure. Only that is taken back: the saver itself
//     still runs, without asking anybody to sign in.
// All of them are read by Windows at the moment it needs them, so nothing has to run in the user's session.
// No request to keep the display lit is made: the display may go off, it only does not lock any more, and a lit monitor
// all night would be a cost nobody asked for.
//
// A policy of the computer is never changed and is said plainly where it locks all the same (Policy below). Win+L, an
// administrator's lock and every unlock stay as they are.
//
// What stood before is written to a file of the Host's own (keep_unlocked_store.hpp) BEFORE Windows' value is, and put back
// when the choice goes off and when the Host is removed: a value that was not there is taken away again. It is on the disk
// there before the record forgets it, and a removal turns the choice off as well: a Host installed again asks anew. A value that is not
// ours any more when it is put back was changed by somebody in Windows since; theirs stays. While the choice is on, a value
// that Windows would lock by again (another power plan, a change in Windows' settings) is set again, and what was found there
// is what will be put back.
//
// Every decision is here and runs on what `Access` gives it; the calls to Windows are in keep_unlocked_native.hpp, which only
// the Host's two programs compile.
#include "support.hpp"
#include "operational_log.hpp"
#include <functional>
#include <mutex>
#include <optional>

namespace host::unlocked {
inline constexpr char protocol[] = "keep-unlocked-v1";

// Windows' settings, as the bits of a diagnostics row (hostAction 312: expected, missing).
enum Setting : uint32_t { wakeMains = 1, wakeBattery = 2, away = 4, saver = 8 };
// The computer's policies that lock it whatever a person chose, as the bits of `cause`: sign in on waking on mains and on
// battery, the limit of idle time (InactivityTimeoutSecs), the one a device management sets, a policy's own screen saver.
enum Policy : uint32_t { policyMains = 1, policyBattery = 2, policyIdle = 4, policyDevice = 8, policySaver = 16 };
inline constexpr uint32_t neverLock = 0xFFFFFFFFu;

// A registry value with its type, as it stands: put back byte for byte. Nothing: there is no such value.
struct Value { uint32_t type = 0; std::string data; bool operator==(const Value&) const = default; };
using Held = std::optional<Value>;
struct WakeRead { uint32_t error = 0, value = 0; };
struct UserRead { uint32_t error = 0; Held value; };
// locks: Policy bits in the way. decided: the Setting bits a policy decides (either way); those are left alone.
struct Policies { uint32_t locks = 0, decided = 0; };

inline Value number(uint32_t value) { Value out{4, {}}; for (int i = 0; i < 4; ++i) out.data += char(uint8_t(value >> (8 * i))); return out; }  // REG_DWORD
inline Value text(const std::string& value) { Value out{1, {}}; for (const char c : value) { out.data += c; out.data += '\0'; } out.data += std::string(2, '\0'); return out; }  // REG_SZ
// As winlogon reads it: four bytes are the number whatever the type says, and no number is no delay lock.
inline std::optional<uint32_t> delayOf(const Held& value) {
  if (!value || value->data.size() != 4) return std::nullopt;
  uint32_t out = 0; for (int i = 0; i < 4; ++i) out |= uint32_t(uint8_t(value->data[size_t(i)])) << (8 * i); return out;
}
// A text or a number that is not 0.
inline bool asks(const Held& value) {
  if (!value) return false;
  if (value->type == 4) return delayOf(value).value_or(0) != 0;
  if (value->type != 1) return false;
  size_t at = 0; const auto& data = value->data;
  const auto unit = [&](size_t n) { return n + 1 < data.size() && !data[n + 1] ? data[n] : '\0'; };
  while (unit(at) == ' ') at += 2;
  for (bool any = false;; at += 2) { const char c = unit(at); if (c < '0' || c > '9') return any; if (c != '0') any = true; }
}
// Whether a screen saver asks for a sign-in: it is told to, it is not switched off, and there is one.
inline bool saverLocks(const Held& secure, const Held& active, const Held& program) { return asks(secure) && (!active || asks(active)) && program && program->data.size() > 2; }
// What the Host writes.
inline Value ours(uint32_t setting) { return setting == away ? number(neverLock) : text("0"); }

// ---- The record of what stood before ----------------------------------------
struct Plan { std::string id; std::optional<uint32_t> mains, battery; bool operator==(const Plan&) const = default; };
// A kept value: nothing (not changed by the Host), or what stood there (which may be: no value).
struct User { std::string sid; std::optional<Held> away, saver; bool operator==(const User&) const = default; };
struct State {
  bool on = false;       // the choice this was done for
  bool user = false;     // somebody was signed in then
  bool done = true;      // false while Windows' values are being written: what was kept is on the disk, how it went is not yet
  uint32_t policy = 0, refused = 0, error = 0;
  std::vector<Plan> plans; std::vector<User> users;
  bool operator==(const State&) const = default;
  bool keeps() const { return !plans.empty() || !users.empty(); }
};
inline constexpr size_t mostPlans = 32, mostUsers = 64, stateBytes = 32768, valueBytes = 64;
inline bool planId(const std::string& id) {
  if (id.size() != 36) return false;
  for (size_t i = 0; i < id.size(); ++i) { const char c = id[i]; if (i == 8 || i == 13 || i == 18 || i == 23 ? c != '-' : !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false; }
  return true;
}
inline bool userSid(const std::string& sid) { return sid.size() > 6 && sid.size() <= 184 && sid.rfind("S-1-", 0) == 0 && sid.find_first_not_of("0123456789-", 4) == std::string::npos; }

inline std::string heldJson(const Held& value) {
  if (!value) return "null";
  static const char digits[] = "0123456789abcdef"; std::string hex;
  for (const char c : value->data) { hex += digits[uint8_t(c) >> 4]; hex += digits[uint8_t(c) & 15]; }
  return "{\"type\":" + std::to_string(value->type) + ",\"data\":\"" + hex + "\"}";
}
inline std::string stateJson(const State& state) {
  std::string out = std::string("{\"version\":1,\"on\":") + (state.on ? "true" : "false") + ",\"user\":" + (state.user ? "true" : "false") + ",\"done\":" + (state.done ? "true" : "false") +
    ",\"policy\":" + std::to_string(state.policy) + ",\"refused\":" + std::to_string(state.refused) + ",\"error\":" + std::to_string(state.error) + ",\"plans\":[";
  bool first = true;
  for (const auto& plan : state.plans) {
    out += std::string(first ? "" : ",") + "{\"id\":" + jsonQuote(plan.id) + (plan.mains ? ",\"mains\":" + std::to_string(*plan.mains) : "") + (plan.battery ? ",\"battery\":" + std::to_string(*plan.battery) : "") + '}'; first = false;
  }
  out += "],\"users\":["; first = true;
  for (const auto& user : state.users) {
    out += std::string(first ? "" : ",") + "{\"sid\":" + jsonQuote(user.sid) + (user.away ? ",\"away\":" + heldJson(*user.away) : "") + (user.saver ? ",\"saver\":" + heldJson(*user.saver) : "") + '}'; first = false;
  }
  return out + "]}";
}
// Throws for anything the Host does not write itself: a record that cannot be read is not an empty one.
inline State parseState(const std::string& bytes) {
  const auto bad = [] { return std::runtime_error("keep_unlocked_state_invalid"); };
  const auto uint = [&](const Json& json, uint32_t most = 0xFFFFFFFFu) { const auto* n = std::get_if<double>(&json.value); if (!n || *n < 0 || *n > most || std::floor(*n) != *n) throw bad(); return uint32_t(*n); };
  const auto flag = [&](const Json& json) { const auto* b = std::get_if<bool>(&json.value); if (!b) throw bad(); return *b; };
  const auto rows = [&](const Json& json, size_t most) -> const Json::Array& { const auto* list = std::get_if<Json::Array>(&json.value); if (!list || list->size() > most) throw bad(); return *list; };
  const auto held = [&](const Json& json) -> Held {
    if (std::holds_alternative<std::nullptr_t>(json.value)) return std::nullopt;
    Value out{uint(json.get("type")), {}}; const auto hex = json.get("data").string(); const auto* given = std::get_if<std::string>(&json.get("data").value);
    if (!given || hex.size() % 2 || hex.size() > 2 * valueBytes) throw bad();
    const auto digit = [&](char c) { if (c >= '0' && c <= '9') return c - '0'; if (c >= 'a' && c <= 'f') return c - 'a' + 10; throw bad(); };
    for (size_t i = 0; i < hex.size(); i += 2) out.data += char(digit(hex[i]) * 16 + digit(hex[i + 1]));
    return out;
  };
  if (bytes.size() > stateBytes) throw bad();
  const auto json = JsonParser::parse(bytes); if (uint(json.get("version")) != 1) throw bad();
  State out; out.on = flag(json.get("on")); out.user = flag(json.get("user")); out.done = flag(json.get("done")); out.policy = uint(json.get("policy")); out.refused = uint(json.get("refused")); out.error = uint(json.get("error"));
  const auto has = [](const Json& row, const char* key) { return std::get<Json::Object>(row.value).count(key) != 0; };
  for (const auto& row : rows(json.get("plans"), mostPlans)) {
    Plan plan{row.get("id").string(), {}, {}}; if (!planId(plan.id)) throw bad();
    if (has(row, "mains")) plan.mains = uint(row.get("mains")); if (has(row, "battery")) plan.battery = uint(row.get("battery"));
    for (const auto& other : out.plans) if (other.id == plan.id) throw bad(); out.plans.push_back(std::move(plan));
  }
  for (const auto& row : rows(json.get("users"), mostUsers)) {
    User user{row.get("sid").string(), {}, {}}; if (!userSid(user.sid)) throw bad();
    if (has(row, "away")) user.away = held(row.get("away")); if (has(row, "saver")) user.saver = held(row.get("saver"));
    for (const auto& other : out.users) if (other.sid == user.sid) throw bad(); out.users.push_back(std::move(user));
  }
  return out;
}

// ---- Windows, as the decisions see it ---------------------------------------
// hostAction 312 `format`: what made the Host look.
enum class Why : uint32_t { start = 1, choice = 2, signIn = 3, unlock = 4, power = 5, removal = 6 };
// One diagnostics row (hostAction 312); -1 leaves a field out. Numbers only: no name, no SID, no power plan.
//   stage 1 the choice is on: format = why it was looked at, items = values written now, expected = the settings that
//     Windows does not lock by now, missing = those it refused, win32 = the first error, cause = policies that lock all the
//     same, changed = a value of ours had been changed since, active = somebody is signed in. Where something was written,
//     what Windows would have locked by until then, as stage 4 tells it: dropped = the settings, runSeconds =
//     DelayLockInterval where it is set.
//   stage 2 it is off again, stage 3 the Host is removed: items = values put back, dropped = those somebody changed since
//     (left as they are), missing and win32 as above, pending = of a user who is not signed in, put back at the next sign-in.
//   stage 4 Windows was locked, whoever did it: format = the display at that moment (0 not known, 1 on, 2 dimmed, 3 off),
//     stale = for how many ms it had been so, runSeconds = seconds since the computer woke up, expected = the settings
//     Windows locks by as they stood, items = DelayLockInterval where it is set, cause = policies, active = the choice is on.
//     Facts only: a row with the display on and no wake-up before it is a person's Win+L as well as an idle limit's lock.
struct Row { uint32_t stage = 0; int64_t format = -1, items = -1, expected = -1, missing = -1, dropped = -1, cause = -1, win32 = -1, stale = -1, runSeconds = -1, changed = -1, active = -1, pending = -1, ok = -1; bool operator==(const Row&) const = default; };
inline void recordRow(const Row& row) {
  recordHostEvent("hostAction", {{"action", 312}, {"stage", row.stage}, {"format", row.format}, {"items", row.items}, {"expected", row.expected}, {"missing", row.missing}, {"dropped", row.dropped}, {"cause", row.cause},
    {"win32", row.win32}, {"stale", row.stale}, {"runSeconds", row.runSeconds}, {"changed", row.changed}, {"active", row.active}, {"pending", row.pending}, {"ok", row.ok}});
}
struct Access {
  // The power plan in use ("" when Windows does not say) and "sign in on waking" of a plan. usePlan makes a written value
  // count; it does nothing for a plan that is not the one in use.
  std::function<std::string()> plan;
  std::function<WakeRead(const std::string& plan, bool battery)> wake;
  std::function<uint32_t(const std::string& plan, bool battery, uint32_t value)> setWake;
  std::function<uint32_t(const std::string& plan)> usePlan;
  // The person signed in at the computer itself (a SID; "" when there is nobody), and the two values of a user whose
  // settings Windows has loaded (reach). Writing no value takes it away.
  std::function<std::string()> user;
  std::function<bool(const std::string& sid)> reach;
  std::function<UserRead(const std::string& sid, uint32_t setting)> read;
  std::function<uint32_t(const std::string& sid, uint32_t setting, const Held& value)> write;
  std::function<Policies(const std::string& sid)> policies;
  // Has Windows write what it holds in memory: a user's values, or ("") the power plans.
  std::function<uint32_t(const std::string& sid)> flush;
  // Whether the user's own screen saver would ask for a sign-in: one is set, switched on, and told to.
  std::function<bool(const std::string& sid)> saverAsks;
  // The choice as its file says it, and the record of what stood before (nothing: there is none). load throws when there is
  // one that cannot be read, save when it was not written.
  std::function<std::optional<bool>()> choice;
  std::function<void(bool)> choose;
  std::function<std::optional<std::string>()> load;
  std::function<void(const std::string&)> save;
  std::function<void(const Row&)> record;
};
// Win32 numbers, so that this file needs no Windows to be tested with.
inline constexpr uint32_t notFound = 2, invalidData = 13, writeFault = 29;

class KeepUnlocked {
 public:
  explicit KeepUnlocked(Access access) : access_(std::move(access)) {}

  // Makes Windows what the choice says. Called when something could have changed it (Why), never on a clock alone. False
  // when a user's settings could not be reached: Windows may be about to load them (Guard).
  bool check(Why why, uint64_t nowMs) {
    std::lock_guard lock(mutex_);
    if (!access_.load) return true;  // no Windows behind it
    bool on = false; try { on = access_.choice && access_.choice().value_or(false); } catch (...) { }
    State state; bool had = false;
    try { const auto bytes = access_.load(); had = bytes.has_value(); if (bytes) state = parseState(*bytes); }
    catch (...) {
      // Without what stood before nothing can be put back, so nothing is written either, until a person turns the switch
      // on anew: what such a record held is lost whatever is done. One that only could not be opened is not given up.
      if (!on || !had || why != Why::choice) {
        if (on) tell({1, int64_t(why), 0, 0, wakeMains | wakeBattery | away | saver, -1, 0, invalidData, -1, -1, 0, -1, -1, 0}, why, nowMs);
        return true;
      }
      state = {};
    }
    if (on) return apply(std::move(state), why, nowMs);
    if (state.on || state.keeps()) putBack(std::move(state), why, 2);
    return !waiting_;
  }
  // The Host is being removed: everything goes back whatever the choice says, and the choice with it, first: a service that
  // has not stopped would otherwise do it again. True when nothing is left to be put back.
  bool remove() {
    std::lock_guard lock(mutex_);
    if (!access_.load) return true;
    try { if (access_.choice && access_.choose && access_.choice().value_or(false)) access_.choose(false); } catch (...) { }
    State state;
    try { const auto bytes = access_.load(); if (!bytes) return true; state = parseState(*bytes); }
    catch (...) { Row row{3}; row.format = int64_t(Why::removal); row.items = 0; row.missing = wakeMains | wakeBattery | away | saver; row.win32 = invalidData; row.ok = 0; if (access_.record) access_.record(row); return false; }
    return !state.on && !state.keeps() ? true : putBack(std::move(state), Why::removal, 3);
  }
  // Windows was locked (stage 4): what it would lock by as it stands now, beside what is known of the display and the sleep.
  void locked(uint32_t display, std::optional<uint64_t> displayMs, std::optional<uint64_t> wokeMs) {
    std::lock_guard lock(mutex_);
    if (!access_.load || !access_.record) return;
    Row row{4}; row.format = display; if (displayMs) row.stale = bounded(*displayMs); if (wokeMs) row.runSeconds = bounded(*wokeMs / 1000);
    try { row.active = access_.choice && access_.choice().value_or(false); } catch (...) { }
    try {
      uint32_t asking = 0; const auto plan = access_.plan(), user = access_.user();
      if (planId(plan)) for (const bool battery : {false, true}) if (const auto seen = access_.wake(plan, battery); !seen.error && seen.value) asking |= battery ? wakeBattery : wakeMains;
      if (!user.empty() && access_.reach(user)) {
        const auto delay = delayOf(access_.read(user, away).value); if (delay) { row.items = *delay; if (*delay != neverLock) asking |= away; }
        if (access_.saverAsks && access_.saverAsks(user)) asking |= saver;
      }
      row.expected = asking; row.cause = access_.policies(user).locks;
    } catch (...) { }
    access_.record(row);
  }

 private:
  static int64_t bounded(uint64_t value) { return int64_t(value < 0xFFFFFFFFu ? value : 0xFFFFFFFFu); }
  struct Count { uint32_t wrote = 0, left = 0, holds = 0, refused = 0, error = 0, waiting = 0; bool changed = false;
    void refuse(uint32_t setting, uint32_t code) { refused |= setting; if (!error) error = code; } };

  bool apply(State state, Why why, uint64_t nowMs) {
    Count count; State next = state; next.on = true;
    const auto plan = access_.plan(), user = access_.user(); const bool present = userSid(user) && access_.reach(user);
    const auto policies = access_.policies(present ? user : std::string());
    uint32_t wanted = 0, locked = 0; std::optional<uint32_t> delay;
    // Another value than ours where ours was written: somebody, or Windows, changed it since. It is what is put back.
    const auto keep = [&](auto& kept, auto now, uint32_t setting) { if (kept && !(state.refused & setting)) count.changed = true; kept = std::move(now); wanted |= setting; };
    for (const bool battery : {false, true}) {
      const uint32_t setting = battery ? wakeBattery : wakeMains; if (policies.decided & setting) continue;
      if (!planId(plan)) { count.refuse(setting, notFound); continue; }
      const auto seen = access_.wake(plan, battery); if (seen.error) { count.refuse(setting, seen.error); continue; }
      if (!seen.value) { count.holds |= setting; continue; }
      locked |= setting;
      auto* entry = entryOf(next.plans, plan, &Plan::id, mostPlans); if (!entry) { count.refuse(setting, writeFault); continue; }
      keep(battery ? entry->battery : entry->mains, seen.value, setting);
    }
    if (present) for (const uint32_t setting : {uint32_t(away), uint32_t(saver)}) {
      if (policies.decided & setting) continue;
      const auto seen = access_.read(user, setting); if (seen.error) { count.refuse(setting, seen.error); continue; }
      if (setting == away ? delayOf(seen.value) == neverLock : !asks(seen.value)) { count.holds |= setting; continue; }
      if (setting == away) { delay = delayOf(seen.value); if (delay) locked |= away; } else if (access_.saverAsks && access_.saverAsks(user)) locked |= saver;
      auto* entry = entryOf(next.users, user, &User::sid, mostUsers); if (!entry) { count.refuse(setting, writeFault); continue; }
      keep(setting == away ? entry->away : entry->saver, std::optional<Held>(seen.value), setting);
    }
    next.user = present; next.policy = policies.locks;
    if (wanted) {
      // The one rule of this file: what stood before is on the disk before Windows' value is touched.
      next.refused = count.refused | wanted; next.error = count.error; next.done = false;
      if (!save(next)) { count.refuse(wanted, writeFault); next = state; next.on = true; next.user = present; next.policy = policies.locks; }
      else {
        bool usePlan = false;
        for (const bool battery : {false, true}) if (const uint32_t setting = battery ? wakeBattery : wakeMains; wanted & setting) {
          const auto error = access_.setWake(plan, battery, 0); usePlan |= !error;
          settle(count, setting, error, [&] { const auto now = access_.wake(plan, battery); return !now.error && !now.value; });
        }
        if (usePlan) if (const auto error = access_.usePlan(plan)) { count.refuse(wanted & (wakeMains | wakeBattery), error); count.holds &= ~uint32_t(wakeMains | wakeBattery); }
        for (const uint32_t setting : {uint32_t(away), uint32_t(saver)}) if (wanted & setting)
          settle(count, setting, access_.write(user, setting, ours(setting)), [&] { const auto now = access_.read(user, setting); return !now.error && now.value == ours(setting); });
      }
    }
    next.refused = count.refused; next.error = count.error; next.done = true;
    if (next != state) (void)save(next);
    tell({1, int64_t(why), count.wrote, count.holds, count.refused, wanted ? int64_t(locked) : -1, policies.locks, count.error, -1, delay ? int64_t(*delay) : -1, count.changed, present, -1, !count.refused}, why, nowMs);
    return present;
  }

  bool putBack(State state, Why why, uint32_t stage) {
    Count count; State next;
    for (auto plan : state.plans) {
      bool use = false, back = false; const auto stood = plan;
      for (const bool battery : {false, true}) {
        auto& kept = battery ? plan.battery : plan.mains; if (!kept) continue;
        const uint32_t setting = battery ? wakeBattery : wakeMains; const auto seen = access_.wake(plan.id, battery);
        if (seen.error == notFound) { kept.reset(); continue; }  // that plan is gone
        if (seen.error) { count.refuse(setting, seen.error); continue; }
        // As it was already: the last time it may not have reached the disk.
        if (seen.value) { if (seen.value != *kept) ++count.left; else back = true; kept.reset(); continue; }
        const auto error = access_.setWake(plan.id, battery, *kept); const auto want = *kept; use |= !error;
        if (settle(count, setting, error, [&] { const auto now = access_.wake(plan.id, battery); return !now.error && now.value == want; })) kept.reset();
      }
      if (use) if (const auto error = access_.usePlan(plan.id)) count.refuse(wakeMains | wakeBattery, error);
      // Without this a power cut could bring the Host's value back after the record had forgotten what stood before.
      if (use || back) if (const auto error = access_.flush("")) { count.refuse(wakeMains | wakeBattery, error); plan = stood; }
      if (plan.mains || plan.battery) next.plans.push_back(plan);
    }
    for (auto user : state.users) {
      if (!access_.reach(user.sid)) { ++count.waiting; next.users.push_back(user); continue; }
      const auto stood = user; uint32_t back = 0;
      for (const uint32_t setting : {uint32_t(away), uint32_t(saver)}) {
        auto& kept = setting == away ? user.away : user.saver; if (!kept) continue;
        const auto seen = access_.read(user.sid, setting); if (seen.error) { count.refuse(setting, seen.error); continue; }
        if (seen.value != ours(setting)) { if (seen.value != *kept) ++count.left; else back |= setting; kept.reset(); continue; }
        const auto want = *kept;
        if (settle(count, setting, access_.write(user.sid, setting, want), [&] { const auto now = access_.read(user.sid, setting); return !now.error && now.value == want; })) { kept.reset(); back |= setting; }
      }
      if (back) if (const auto error = access_.flush(user.sid)) { count.refuse(back, error); user = stood; }
      if (user.away || user.saver) next.users.push_back(user);
    }
    waiting_ = count.waiting != 0;
    next.refused = count.refused; next.error = count.error;
    // A record that stays too long does no harm: what it names is not ours any more, and is left alone the next time.
    if (next != state) (void)save(next);
    Row row{stage}; row.format = int64_t(why); row.items = count.wrote; row.dropped = count.left; row.missing = count.refused; row.win32 = count.error; row.pending = count.waiting != 0; row.ok = !count.refused;
    // A user who never comes back would leave a row at every start.
    if (state.on || count.wrote || count.left || count.refused != state.refused || stage == 3) { last_.reset(); if (access_.record) access_.record(row); }
    return !next.keeps();
  }

  template<class Good> static bool settle(Count& count, uint32_t setting, uint32_t error, Good&& good) {
    if (!error && good()) { ++count.wrote; count.holds |= setting; return true; }
    count.refuse(setting, error ? error : writeFault); return false;
  }
  template<class Entry> static Entry* entryOf(std::vector<Entry>& entries, const std::string& id, std::string Entry::* name, size_t most) {
    for (auto& entry : entries) if (entry.*name == id) return &entry;
    if (entries.size() >= most) return nullptr;
    entries.push_back({}); entries.back().*name = id; return &entries.back();
  }
  bool save(const State& state) { try { access_.save(stateJson(state)); return true; } catch (...) { return false; } }
  // A start and everything that is not as the last row said are written. What only came again (something else
  // on this computer keeps changing the same value back) is written once an hour.
  void tell(const Row& row, Why why, uint64_t nowMs) {
    Row same = row; if (last_) { same.format = last_->format; same.items = last_->items; same.changed = last_->changed; same.dropped = last_->dropped; same.runSeconds = last_->runSeconds; }
    const bool news = why == Why::start || !last_ || same != *last_;
    if (!news) { if (!row.items || (againMs_ && nowMs - *againMs_ < 3600000)) return; againMs_ = nowMs; }
    last_ = row; if (access_.record) access_.record(row);
  }
  Access access_; std::mutex mutex_; std::optional<Row> last_; std::optional<uint64_t> againMs_; bool waiting_ = false;
};

// ---- What Windows says by itself --------------------------------------------
// The display's state, the last wake-up, and that Windows would ask for a sign-in on waking again (its own notifications, on
// its threads), and the moment Windows was locked. Nothing is asked on a clock.
class Watch {
 public:
  // Windows' number of the display: 0 off, 1 on, 2 dimmed.
  void display(uint32_t state, uint64_t nowMs) { std::lock_guard lock(mutex_); const uint32_t shown = state == 0 ? 3 : state == 1 ? 1 : state == 2 ? 2 : 0; if (shown != display_) { display_ = shown; displayAt_ = nowMs; } }
  void woke(uint64_t nowMs) { std::lock_guard lock(mutex_); wokeAt_ = nowMs; }
  void wakeAsks(uint32_t value) { if (value) { std::lock_guard lock(mutex_); asked_ = true; } }
  // Windows locks as the display goes off; which of the two it tells first is not said. A lock with the display on is
  // therefore looked at again a moment later.
  void locked(uint64_t nowMs) { std::lock_guard lock(mutex_); lockedAt_ = nowMs; }
  struct Lock { uint32_t display = 0; std::optional<uint64_t> displayMs, wokeMs; };
  static constexpr uint64_t settleMs = 2000, againMs = 60000;
  std::optional<Lock> takeLock(uint64_t nowMs) {
    std::lock_guard lock(mutex_);
    if (!lockedAt_ || (display_ != 3 && nowMs - *lockedAt_ < settleMs)) return std::nullopt;
    const auto at = *lockedAt_; lockedAt_.reset(); const auto before = [&](uint64_t then) { return at > then ? at - then : 0; };
    Lock out{display_, {}, {}}; if (display_) out.displayMs = before(displayAt_); if (wokeAt_) out.wokeMs = before(*wokeAt_); return out;
  }
  // Another program that keeps writing its own value gets one answer a minute, not one each time.
  bool takeAsked(uint64_t nowMs) {
    std::lock_guard lock(mutex_); if (!asked_ || (answered_ && nowMs - *answered_ < againMs)) return false;
    asked_ = false; answered_ = nowMs; return true;
  }
 private:
  std::mutex mutex_; uint32_t display_ = 0; uint64_t displayAt_ = 0; std::optional<uint64_t> wokeAt_, lockedAt_, answered_; bool asked_ = false;
};

// What the service's loop does with both. Session types are Windows' own numbers (WTS_*).
class Guard {
 public:
  Guard(Access access, Watch& watch) : keep_(std::move(access)), watch_(watch) {}
  void start(uint64_t nowMs) { keep_.check(Why::start, nowMs); }
  // Host settings wrote a choice and told the service.
  void chosen(uint64_t nowMs) { keep_.check(Why::choice, nowMs); }
  // console: the session is the one at the computer itself.
  void session(uint32_t type, bool console, uint64_t nowMs) {
    if (type == 7) { if (console) watch_.locked(nowMs); }                                  // WTS_SESSION_LOCK
    else if (type == 5 || type == 1) { looks_ = 0; signedIn(nowMs); }                      // WTS_SESSION_LOGON, WTS_CONSOLE_CONNECT
    else if (type == 8) keep_.check(Why::unlock, nowMs);                                   // WTS_SESSION_UNLOCK
  }
  void tick(uint64_t nowMs) {
    if (const auto lock = watch_.takeLock(nowMs)) keep_.locked(lock->display, lock->displayMs, lock->wokeMs);
    if (watch_.takeAsked(nowMs)) keep_.check(Why::power, nowMs);
    if (look_ && nowMs >= *look_) signedIn(nowMs);
  }
 private:
  // Windows says that somebody signed in before their settings have to be there: three more looks, and no clock after them.
  void signedIn(uint64_t nowMs) {
    static constexpr uint64_t later[]{5000, 15000, 60000}; look_.reset();
    if (!keep_.check(Why::signIn, nowMs) && looks_ < 3) look_ = nowMs + later[looks_++];
  }
  KeepUnlocked keep_; Watch& watch_; std::optional<uint64_t> look_; int looks_ = 0;
};

// ---- Host settings ----------------------------------------------------------
// What the choice has become, for Host settings: "waiting" (the service has not done it yet, on or off, or nobody is signed in),
// "policy" (a policy of the computer locks it all the same), "refused" (Windows did not take a value, or the record cannot be
// read), "on"; and off: "off",
// or "left" (something could not be put back, or what stood before cannot be read).
inline const char* stateWord(bool on, const std::optional<State>& state) {
  if (!on) return !state || (!state->on && state->refused) ? "left" : state->on ? "waiting" : "off";
  if (!state) return "refused";
  if (!state->on || !state->done) return "waiting";
  return state->policy ? "policy" : state->refused ? "refused" : state->user ? "on" : "waiting";
}
inline std::optional<State> stateOf(const std::function<std::optional<std::string>()>& load) {
  try { if (const auto bytes = load()) return parseState(*bytes); return State{}; } catch (...) { return std::nullopt; }
}
}
