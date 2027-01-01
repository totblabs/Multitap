// keep-unlocked-v1: every rule of "자동으로 잠그지 않기" on a Windows that is a few tables in this file. No setting of the
// computer this runs on is read or written, and the last test shows that it could not be: the calls to Windows are compiled
// into MultitapHost.exe and MultitapHostTool.exe only.
#include "keep_unlocked_native.hpp"
#include <cstdio>
#include <fstream>
#include <map>

using namespace host;
using namespace host::unlocked;
#ifdef MULTITAP_HOST_PRODUCT
#error This test must never be built with the calls that change how Windows locks.
#endif

namespace {
long long checks = 0;
void require(bool value, const char* reason) { if (!value) throw std::runtime_error(reason); ++checks; }
const std::string balanced = "381b4222-f694-41f0-9685-ff5bb260df2e", fast = "8c5e7fda-e8bf-4a96-9a85-a6e23a8c635c";
const std::string one = "S-1-5-21-1-2-3-1001", two = "S-1-5-21-1-2-3-1002";

// Windows: what it would lock by, and every write in the order it came.
struct Windows {
  struct Person { bool loaded = true; Held away, saver; bool program = true; };
  std::map<std::string, std::pair<uint32_t, uint32_t>> plans{{balanced, {1, 1}}, {fast, {1, 1}}};
  std::string active = balanced, used = balanced, console = one;
  std::map<std::string, Person> people{{one, {}}, {two, {false, {}, {}}}};
  Policies policy; std::optional<bool> choice = true; std::optional<std::string> file;
  bool saves = true, loads = true; uint32_t refusePlan = 0, refuseUse = 0, refuseUser = 0, refuseFlush = 0; bool swallow = false;
  int writes = 0, files = 0; std::vector<Row> rows; std::string broken; std::vector<std::string> unflushed;  // written, and not yet on Windows' disk

  State kept() const { return file ? parseState(*file) : State{}; }
  // The rule that matters most: whatever is about to be replaced is already on the disk.
  void before(bool there, const char* what) { ++writes; if (!there) broken = what; }
  Access access() {
    Access out;
    out.plan = [this] { return active; };
    out.wake = [this](const std::string& plan, bool battery) -> WakeRead { const auto found = plans.find(plan); if (found == plans.end()) return {notFound, 0}; return {0, battery ? found->second.second : found->second.first}; };
    out.setWake = [this](const std::string& plan, bool battery, uint32_t value) -> uint32_t {
      if (refusePlan) return refusePlan; auto& now = plans.at(plan); auto& at = battery ? now.second : now.first;
      if (!value) { bool there = false; for (const auto& entry : kept().plans) if (entry.id == plan) there = (battery ? entry.battery : entry.mains) == at; before(there, "A power plan was changed before its value was saved"); } else ++writes;
      if (!swallow) at = value; if (value) unflushed.push_back(""); return 0;
    };
    out.usePlan = [this](const std::string& plan) -> uint32_t { if (refuseUse) return refuseUse; if (plan == active) used = plan; return 0; };
    out.user = [this] { return console; };
    out.reach = [this](const std::string& sid) { const auto found = people.find(sid); return found != people.end() && found->second.loaded; };
    out.read = [this](const std::string& sid, uint32_t setting) -> UserRead { const auto& person = people.at(sid); return {0, setting == away ? person.away : person.saver}; };
    out.write = [this](const std::string& sid, uint32_t setting, const Held& value) -> uint32_t {
      if (refuseUser) return refuseUser; auto& person = people.at(sid); auto& at = setting == away ? person.away : person.saver;
      if (value == Held(ours(setting))) { bool there = false; for (const auto& entry : kept().users) if (entry.sid == sid) { const auto& old = setting == away ? entry.away : entry.saver; there = old && *old == at; } before(there, "A user's value was changed before it was saved"); } else ++writes;
      if (!swallow) at = value; if (value != Held(ours(setting))) unflushed.push_back(sid); return 0;
    };
    out.flush = [this](const std::string& sid) -> uint32_t { if (!sid.empty() && !people.at(sid).loaded) broken = "A user who is not there was written to the disk"; if (!refuseFlush) std::erase(unflushed, sid); return refuseFlush; };
    out.saverAsks = [this](const std::string& sid) { const auto& person = people.at(sid); return saverLocks(person.saver, {}, person.program ? Held(text("a.scr")) : Held{}); };
    out.policies = [this](const std::string& sid) { auto found = policy; if (sid.empty()) found.locks &= ~uint32_t(policySaver); return found; };
    out.choice = [this] { return choice; }; out.choose = [this](bool on) { choice = on; };
    out.load = [this]() -> std::optional<std::string> { if (!loads) throw std::runtime_error("unreadable"); return file; };
    // What was put back is on the disk before the record forgets what stood there.
    out.save = [this](const std::string& bytes) { if (!saves) throw std::runtime_error("disk"); const auto next = parseState(bytes); file = bytes; ++files;
      for (const auto& at : unflushed) { bool held = false; if (at.empty()) held = !next.plans.empty(); else for (const auto& user : next.users) held |= user.sid == at; if (!held) broken = "The record forgot a value that Windows had not written yet"; } };
    out.record = [this](const Row& row) { rows.push_back(row); };
    return out;
  }
  bool quiet() const { return writes == 0 && !file && rows.empty(); }
  bool locksByItself() const {
    const auto& plan = plans.at(active); if (plan.first || plan.second) return true;
    const auto found = people.find(console); if (found == people.end()) return false;
    const auto delay = delayOf(found->second.away); return (delay && *delay != neverLock) || asks(found->second.saver);
  }
  Row last() const { return rows.empty() ? Row{} : rows.back(); }
};
#define ORDERED(w) require((w).broken.empty(), (w).broken.c_str())

void values() {
  require(delayOf(number(60)) == 60u && delayOf(number(neverLock)) == neverLock && !delayOf({}) && !delayOf(text("60")), "The delay is not read as Windows reads it");
  require(asks(text("1")) && asks(number(1)) && !asks(text("0")) && !asks(number(0)) && !asks({}) && !asks(text("")) && !asks(text("yes")) && asks(text(" 1")) && asks(text("10")), "A screen saver that asks was misread");
  require(!asks(Value{1, "1"}) && !asks(Value{1, ""}) && !asks(Value{3, std::string("1\0\0\0", 4)}), "Bytes that are no text were a number");
  require(ours(away) == number(neverLock) && ours(saver) == text("0") && ours(saver).data == std::string("0\0\0\0", 4) && ours(away).data == "\xFF\xFF\xFF\xFF" && ours(away).type == 4 && ours(saver).type == 1, "What the Host writes changed");
  require(saverLocks(text("1"), {}, text("a.scr")) && saverLocks(text("1"), text("1"), text("a.scr")) && !saverLocks(text("1"), text("0"), text("a.scr")) && !saverLocks(text("1"), {}, {}) && !saverLocks(text("1"), {}, text("")) && !saverLocks(text("0"), {}, text("a.scr")) && !saverLocks({}, {}, text("a.scr")), "A policy's screen saver was misjudged");
  State state; state.on = true; state.user = true; state.policy = 5; state.refused = 2; state.error = 1260; state.done = false;
  state.plans = {{balanced, 1u, std::nullopt}, {fast, std::nullopt, 7u}};
  state.users = {{one, Held{}, std::nullopt}, {two, Held(number(60)), Held(Value{1, std::string("\x31\0\xff\0\0\0", 6)})}};
  require(parseState(stateJson(state)) == state && parseState(stateJson(State{})) == State{}, "The record does not come back as it was written");
  const auto good = stateJson(state);
  for (const std::string& wrong : {std::string(), std::string("{}"), std::string("[]"), good.substr(0, good.size() - 1), std::string(stateBytes + 1, ' '), std::string("{\"version\":2") + good.substr(12)}) { bool thrown = false; try { (void)parseState(wrong); } catch (...) { thrown = true; } require(thrown, "A damaged record was read"); }
  for (const auto& [from, to] : std::vector<std::pair<std::string, std::string>>{{"\"on\":true", "\"on\":1"}, {one, "S-1-5-21-1\\\\evil"}, {balanced, "381b4222-f694-41f0-9685-ff5bb260df2x"}, {two, one}, {"ffffffff", "fffffff"}, {"\"done\":false,", ""}, {"\"policy\":5", "\"policy\":-5"}}) {
    auto bytes = good; const auto at = bytes.find(from); if (at == std::string::npos) { require(from == "ffffffff", "The test does not fit the record"); continue; }
    bytes.replace(at, from.size(), to); bool thrown = false; try { (void)parseState(bytes); } catch (...) { thrown = true; } require(thrown, "A record nobody wrote was read");
  }
}

// Off is the default, and a Host nobody turned it on at changes nothing, whatever happens to it.
void offByDefault() {
  for (const auto& choice : {std::optional<bool>{}, std::optional<bool>{false}}) {
    Windows w; w.choice = choice; w.people[one].saver = text("1"); KeepUnlocked keep(w.access());
    for (const auto why : {Why::start, Why::choice, Why::signIn, Why::unlock, Why::power}) keep.check(why, 1);
    require(keep.remove() && w.quiet() && w.locksByItself(), "A Host nobody asked changed how Windows locks");
  }
  Windows w; w.choice = {}; w.loads = false; KeepUnlocked keep(w.access()); keep.check(Why::start, 1); require(w.quiet(), "A record nobody needs was reported");
}

// On and off again, for a value that was there and one that was not.
void onAndOff() {
  for (const Held& delay : {Held{}, Held(number(0)), Held(number(300))}) for (const Held& secure : {Held{}, Held(text("0")), Held(text("1")), Held(number(1))}) {
    Windows w; w.people[one] = {true, delay, secure}; w.plans[balanced] = {1, 0}; const auto people = w.people.at(one); const auto plans = w.plans;
    KeepUnlocked keep(w.access()); keep.check(Why::start, 1); ORDERED(w);
    require(!w.locksByItself() && w.used == balanced && delayOf(w.people[one].away) == neverLock && w.plans[fast] == plans.at(fast) && w.people[two].away == Held{}, "Windows still locks by itself, or something else was changed");
    require(asks(secure) ? w.people[one].saver == Held(text("0")) : w.people[one].saver == secure, "A screen saver that does not ask was changed");
    const int writes = w.writes, files = w.files; const auto rows = w.rows.size();
    require(w.last().stage == 1 && w.last().ok == 1 && w.last().missing == 0 && w.last().cause == 0 && w.last().active == 1 && w.last().items == writes && w.last().expected == (wakeMains | wakeBattery | away | saver) && rows == 1, "What was done was not recorded");
    require(w.last().dropped == int64_t(wakeMains | (delay ? away : 0) | (asks(secure) ? saver : 0)) && w.last().runSeconds == (delay ? int64_t(*delayOf(delay)) : -1), "What Windows would have locked by was not recorded");
    for (const auto why : {Why::signIn, Why::unlock, Why::power, Why::choice}) keep.check(why, 2);
    require(w.writes == writes && w.files == files && w.rows.size() == rows, "Looking again wrote something though nothing had changed");
    w.choice = false; keep.check(Why::choice, 3);
    require(w.people[one].away == people.away && w.people[one].saver == people.saver && w.plans == plans, "Turned off, Windows is not as it was"); ORDERED(w);
    require(w.last().stage == 2 && w.last().ok == 1 && w.last().items == writes && w.last().dropped == 0 && w.last().pending == 0 && w.kept() == State{}, "Turning it off was not recorded, or something was kept");
    const auto after = w.rows.size(); keep.check(Why::start, 4); require(w.rows.size() == after && w.people[one].away == people.away, "A Host turned off did something at its next start");
  }
}

// A start after an update, a restart of Windows or a crash in the middle: what stood before is never lost.
void acrossStarts() {
  Windows w; w.people[one].away = number(60); { KeepUnlocked keep(w.access()); keep.check(Why::start, 1); }
  const auto file = w.file; { KeepUnlocked keep(w.access()); keep.check(Why::start, 1); }
  require(w.file == file && w.kept().users.at(0).away == std::optional<Held>(number(60)) && w.rows.size() == 2, "A second start lost what stood before, or said nothing");
  w.choice = false; { KeepUnlocked keep(w.access()); keep.check(Why::start, 1); } require(w.people[one].away == Held(number(60)) && w.locksByItself(), "A choice turned off while the service was away was not followed");
  // The service ended between the record and the first write, and between the writes and the record of how it went.
  for (const bool wrote : {false, true}) {
    Windows c; c.people[one].away = number(60); { KeepUnlocked keep(c.access()); keep.check(Why::start, 1); }
    auto state = c.kept(); state.done = false; state.refused = wakeMains | wakeBattery | away; c.file = stateJson(state);
    if (!wrote) { c.people[one].away = number(60); c.plans[balanced] = {1, 1}; }
    require(std::string(stateWord(true, c.kept())) == "waiting", "Work under way was told as finished");
    { KeepUnlocked keep(c.access()); keep.check(Why::start, 1); } ORDERED(c);
    require(!c.locksByItself() && c.kept().done && !c.kept().refused && c.kept().users.at(0).away == std::optional<Held>(number(60)), "A start after a crash lost what stood before");
    c.choice = false; KeepUnlocked keep(c.access()); keep.check(Why::start, 1); require(c.people[one].away == Held(number(60)) && c.plans[balanced] == std::pair<uint32_t, uint32_t>{1, 1}, "After a crash Windows was not put back");
  }
}

// Somebody changed the setting in Windows meanwhile: theirs wins on the way back.
void changedMeanwhile() {
  // Noticed while it is on: it is set again (that is what the switch is for) and the newer value is the one put back.
  { Windows w; w.people[one].away = number(60); w.people[one].saver = text("1"); KeepUnlocked keep(w.access()); keep.check(Why::start, 1);
    w.people[one].away = number(900); w.plans[balanced] = {1, 0}; keep.check(Why::power, 2); ORDERED(w);
    require(!w.locksByItself() && w.last().changed == 1 && w.last().items == 2, "A setting changed in Windows was not seen, or not said");
    w.choice = false; keep.check(Why::choice, 3); require(w.people[one].away == Held(number(900)) && w.people[one].saver == Held(text("1")) && w.plans[balanced] == std::pair<uint32_t, uint32_t>{1, 1}, "An older value came back over the person's own"); }
  // Not noticed before it is put back: nothing is written over it. Also one that was taken away.
  for (const Held& theirs : {Held(number(180)), Held{}}) {
    Windows w; w.people[one].away = number(60); KeepUnlocked keep(w.access()); keep.check(Why::start, 1); w.people[one].away = theirs; w.choice = false; keep.check(Why::choice, 2);
    require(w.people[one].away == theirs && w.last().dropped == 1 && w.last().items == 2 && w.kept() == State{}, "The person's own value was overwritten on the way back");
  }
  // They set back exactly what stood there: nothing is theirs or ours any more.
  { Windows w; w.people[one].away = number(60); KeepUnlocked keep(w.access()); keep.check(Why::start, 1); w.people[one].away = number(60); w.plans[balanced] = {1, 1}; w.choice = false; keep.check(Why::choice, 2);
    require(w.people[one].away == Held(number(60)) && w.last().dropped == 0 && w.last().items == 0, "A value that is as it was counted as changed"); }
  // A program that keeps writing its own value leaves a row an hour, not one each time.
  { Windows w; KeepUnlocked keep(w.access()); keep.check(Why::start, 0); for (uint64_t minute = 1; minute <= 180; ++minute) { w.plans[balanced] = {1, 1}; keep.check(Why::power, minute * 60000); require(!w.locksByItself(), "A value changed back was left"); }
    require(w.rows.size() >= 4 && w.rows.size() <= 5, "A value that keeps changing filled the record"); }
}

// Another person at the computer, another power plan.
void anotherUserAnotherPlan() {
  Windows w; w.people[one].away = number(60); w.people[two] = {false, Held(number(300)), Held(text("1"))}; w.console = ""; KeepUnlocked keep(w.access());
  keep.check(Why::start, 1); require(w.last().active == 0 && w.plans[balanced] == std::pair<uint32_t, uint32_t>{0, 0} && w.people[one].away == Held(number(60)) && std::string(stateWord(true, w.kept())) == "waiting", "Without anybody signed in a user's value was changed, or the switch said it was done");
  w.console = one; keep.check(Why::signIn, 2); require(!w.locksByItself() && std::string(stateWord(true, w.kept())) == "on", "A sign-in was not followed");
  w.people[one].loaded = false; w.people[two].loaded = true; w.console = two; w.active = w.used = fast; keep.check(Why::signIn, 3); ORDERED(w);
  require(!w.locksByItself() && w.used == fast && w.kept().users.size() == 2 && w.kept().plans.size() == 2, "Another user or another power plan was not followed");
  w.people[two].loaded = false; w.people[one].loaded = true; w.people[one].away = number(900); w.console = one; keep.check(Why::signIn, 4); require(!w.locksByItself() && w.kept().users.size() == 2, "The first user again was not followed");
  // Off: who is signed out gets theirs at their next sign-in, also after a restart; a plan that is gone is forgotten.
  w.choice = false; w.plans.erase(fast); w.active = balanced; keep.check(Why::choice, 5);
  require(w.people[one].away == Held(number(900)) && delayOf(w.people[two].away) == neverLock && w.last().pending == 1 && w.last().ok == 1 && w.kept().users.size() == 1 && w.kept().plans.empty() && std::string(stateWord(false, w.kept())) == "off", "Who is signed out was forgotten, or a missing plan was a failure");
  KeepUnlocked next(w.access()); const auto rows = w.rows.size(); next.check(Why::start, 6); next.check(Why::signIn, 7); require(w.rows.size() == rows, "Somebody who is not back yet left a row at every start");
  w.people[two].loaded = true; next.check(Why::signIn, 8); require(w.people[two].away == Held(number(300)) && w.people[two].saver == Held(text("1")) && w.kept() == State{} && w.last().stage == 2 && w.last().items == 2, "A user who came back did not get their own settings");
  // On again while somebody's values still wait: what is ours there is never taken for theirs.
  Windows again; again.people[two] = {true, Held(number(300)), {}}; again.console = two; KeepUnlocked both(again.access()); both.check(Why::start, 1); again.people[two].loaded = false; again.console = one; again.choice = false; both.check(Why::choice, 2);
  again.choice = true; both.check(Why::choice, 3); again.people[two].loaded = true; again.console = two; both.check(Why::signIn, 4); again.choice = false; both.check(Why::choice, 5); require(again.people[two].away == Held(number(300)), "The Host's own value was kept as the user's");
  // Many accounts over the years: full is refused, never forgotten.
  Windows many; KeepUnlocked lots(many.access()); for (size_t i = 0; i < mostUsers + 1; ++i) { const auto sid = "S-1-5-21-9-" + std::to_string(i); many.people[sid] = {true, Held(number(60)), {}}; many.console = sid; lots.check(Why::signIn, i); }
  require(many.kept().users.size() == mostUsers && many.people["S-1-5-21-9-" + std::to_string(mostUsers)].away == Held(number(60)) && many.last().missing == away, "A user without room in the record was changed"); ORDERED(many);
}

void policies() {
  // A policy that decides a setting: that one is not touched, the rest is done, and it is said.
  { Windows w; w.people[one].away = number(60); w.policy = {policyMains | policyBattery, wakeMains | wakeBattery}; KeepUnlocked keep(w.access()); keep.check(Why::start, 1);
    require(w.plans[balanced] == std::pair<uint32_t, uint32_t>{1, 1} && delayOf(w.people[one].away) == neverLock && w.last().cause == (policyMains | policyBattery) && w.last().missing == 0 && w.last().ok == 1 && std::string(stateWord(true, w.kept())) == "policy", "A policy's value was written over, or the policy was not said");
    w.policy = {}; keep.check(Why::signIn, 2); require(!w.locksByItself() && w.last().cause == 0 && std::string(stateWord(true, w.kept())) == "on", "A policy that went away was not noticed"); }
  // One that only limits the idle time, and one that decides not to lock.
  { Windows w; w.policy = {policyIdle, 0}; KeepUnlocked keep(w.access()); keep.check(Why::start, 1); require(!w.locksByItself() && w.last().cause == policyIdle && w.kept().policy == policyIdle && std::string(stateWord(true, w.kept())) == "policy", "The limit of idle time was not said"); }
  { Windows w; w.plans[balanced] = {0, 0}; w.people[one].saver = text("1"); w.policy = {0, wakeMains | wakeBattery | saver}; KeepUnlocked keep(w.access()); keep.check(Why::start, 1); require(w.people[one].saver == Held(text("1")) && std::string(stateWord(true, w.kept())) == "on", "A policy that does not lock was told as one that does"); }
}

void refusals() {
  const auto all = wakeMains | wakeBattery | away;
  // What stood before could not be written down: Windows is not touched.
  { Windows w; w.people[one].away = number(60); w.saves = false; KeepUnlocked keep(w.access()); keep.check(Why::start, 1); require(w.writes == 0 && w.last().missing == all && w.last().win32 == writeFault && w.last().ok == 0 && w.last().items == 0, "Windows was changed without a way back"); }
  // The record is there and cannot be read: the same.
  { Windows w; w.file = "{\"version\":1"; KeepUnlocked keep(w.access()); keep.check(Why::start, 1); keep.check(Why::signIn, 2); require(w.writes == 0 && w.file == "{\"version\":1" && w.rows.size() == 1 && w.last().win32 == invalidData && w.last().ok == 0 && !keep.remove() && w.last().stage == 3 && w.writes == 0, "A damaged record was taken for an empty one"); }
  // ... until a person turns the switch on anew. One that only cannot be opened just then is not given up for that.
  { Windows w; w.people[one].away = number(60); w.file = "{\"version\":1"; KeepUnlocked keep(w.access()); keep.check(Why::start, 1); require(w.locksByItself() && std::string(stateWord(true, {})) == "refused", "A record that cannot be read was told as waiting");
    w.loads = false; keep.check(Why::choice, 2); require(w.writes == 0 && w.file == "{\"version\":1", "A record that could not be opened was written over"); w.loads = true;
    keep.check(Why::choice, 3); ORDERED(w); require(!w.locksByItself() && w.last().ok == 1 && w.kept().users.at(0).away == std::optional<Held>(number(60)), "A damaged record kept the switch from working for good"); }
  // Put back, and Windows did not write it to its disk: what stood before is kept until it has.
  { Windows w; w.people[one].away = number(60); KeepUnlocked keep(w.access()); keep.check(Why::start, 1); w.refuseFlush = 112; w.choice = false; keep.check(Why::choice, 2); ORDERED(w);
    require(w.people[one].away == Held(number(60)) && w.kept().users.size() == 1 && w.kept().plans.size() == 1 && w.last().win32 == 112 && w.last().ok == 0 && std::string(stateWord(false, w.kept())) == "left", "A value that is not on the disk was called put back");
    // Looked at again while the disk still refuses: the values are as they were, and that alone is no reason to forget.
    keep.check(Why::power, 3); ORDERED(w); require(w.kept().users.size() == 1 && w.kept().plans.size() == 1, "A second look forgot what Windows had not written yet");
    w.refuseFlush = 0; w.people[one].away = number(neverLock); w.plans[balanced] = {0, 0}; KeepUnlocked next(w.access()); next.check(Why::start, 3); ORDERED(w); require(w.people[one].away == Held(number(60)) && w.plans[balanced] == std::pair<uint32_t, uint32_t>{1, 1} && w.kept() == State{}, "After a power cut Windows stayed as the Host had set it"); }
  // Windows says no.
  { Windows w; w.people[one].away = number(60); w.refuseUser = 5; w.refusePlan = 1260; KeepUnlocked keep(w.access()); keep.check(Why::start, 1); ORDERED(w);
    require(w.last().missing == all && w.last().win32 == 1260 && w.last().ok == 0 && w.last().items == 0 && w.kept().refused == all && std::string(stateWord(true, w.kept())) == "refused", "A refusal was not recorded");
    keep.check(Why::unlock, 2); require(w.rows.size() == 1, "The same refusal was recorded again"); w.refuseUser = w.refusePlan = 0; keep.check(Why::unlock, 3); require(!w.locksByItself() && w.last().ok == 1 && w.last().changed == 0 && w.kept().users.at(0).away == std::optional<Held>(number(60)), "It was not tried again, or the untouched value counted as changed");
    w.refuseUser = 5; w.choice = false; keep.check(Why::choice, 4); require(w.last().stage == 2 && w.last().missing == away && w.last().ok == 0 && std::string(stateWord(false, w.kept())) == "left" && w.kept().users.size() == 1, "A value that could not be put back was forgotten");
    w.refuseUser = 0; keep.check(Why::unlock, 5); require(w.people[one].away == Held(number(60)) && std::string(stateWord(false, w.kept())) == "off", "It was not put back later"); }
  // Says yes and does nothing; takes the value but not the plan it belongs to.
  { Windows w; w.swallow = true; KeepUnlocked keep(w.access()); keep.check(Why::start, 1); require(w.last().missing == all && w.last().win32 == writeFault && w.last().items == 0, "A write that did nothing counted"); }
  { Windows w; w.refuseUse = 1260; KeepUnlocked keep(w.access()); keep.check(Why::start, 1); require(w.last().missing == (wakeMains | wakeBattery) && w.last().win32 == 1260 && !(w.last().expected & (wakeMains | wakeBattery)), "A plan Windows does not use counted"); }
  { Windows w; w.active = ""; KeepUnlocked keep(w.access()); keep.check(Why::start, 1); require(w.last().missing == (wakeMains | wakeBattery) && delayOf(w.people[one].away) == neverLock, "An unknown power plan stopped the rest"); }
}

void removal() {
  Windows w; w.people[one].away = number(60); w.people[one].saver = text("1"); { KeepUnlocked keep(w.access()); keep.check(Why::start, 1); }
  KeepUnlocked tool(w.access()); require(tool.remove() && w.people[one].away == Held(number(60)) && w.people[one].saver == Held(text("1")) && w.plans[balanced] == std::pair<uint32_t, uint32_t>{1, 1} && w.choice == std::optional(false), "Removing the Host with the switch on left Windows changed, or a Host installed again would start with it on"); ORDERED(w);
  { KeepUnlocked again(w.access()); const auto writes = w.writes; again.check(Why::start, 2); require(w.writes == writes && w.locksByItself(), "A Host installed again did what nobody had asked it"); }
  require(w.last().stage == 3 && w.last().format == int64_t(Why::removal) && w.last().items == 4 && w.last().ok == 1, "The removal was not recorded"); const auto rows = w.rows.size(); require(tool.remove() && w.rows.size() == rows, "A second removal did something");
  // A user whose settings cannot be had even then: said, and kept for a Host that is installed again.
  Windows out; out.people[one].away = number(60); { KeepUnlocked keep(out.access()); keep.check(Why::start, 1); } out.people[one].loaded = false; KeepUnlocked late(out.access()); require(!late.remove() && out.last().pending == 1 && out.kept().users.size() == 1, "A user who was not reached counted as done");
}

// The service's loop, and the record of a lock.
void service() {
  Windows w; w.people[one].away = number(60); Watch watch; Guard guard(w.access(), watch); watch.wakeAsks(1); guard.start(1000); guard.tick(1000); require(!w.locksByItself() && w.rows.size() == 1, "The first answer about the power plan was not quiet");
  w.plans[balanced] = {1, 1}; watch.wakeAsks(1); guard.tick(2000); require(w.locksByItself(), "A second answer within the minute"); guard.tick(61000); require(!w.locksByItself(), "Windows' own word about the power plan was not followed"); watch.wakeAsks(0); w.plans[balanced] = {1, 1}; guard.tick(200000); require(w.locksByItself(), "A value that does not ask was followed"); w.plans[balanced] = {0, 0};
  w.choice = false; guard.chosen(210000); require(w.people[one].away == Held(number(60)), "A new choice was not followed"); w.rows.clear();
  // The display had gone off: written at once. The other order: a moment later. On all the time: a person, or an idle limit.
  guard.session(7, true, 300000); guard.tick(300100); require(w.rows.empty(), "A lock was written before the display could say"); watch.display(1, 250000); guard.tick(302000);
  Row row{4}; row.format = 1; row.stale = 50000; row.expected = away | wakeMains | wakeBattery; row.items = 60; row.cause = 0; row.active = 0; require(w.rows.size() == 1 && w.last() == row, "A lock with the display on was written wrongly");
  watch.display(0, 400000); watch.display(0, 400500); watch.woke(390000); guard.session(7, true, 401000); guard.tick(401000); row.format = 3; row.stale = 1000; row.runSeconds = 11; require(w.last() == row && w.rows.size() == 2, "A lock with the display off was written wrongly");
  watch.display(1, 500000); guard.session(7, true, 600000); watch.display(0, 600300); guard.tick(600400); row.stale = 0; row.runSeconds = 210; require(w.last() == row, "A display that went off just after the lock was not its");
  w.people[one].saver = text("1"); w.people[one].program = false; { Windows s; s.people[one].saver = text("1"); s.people[one].program = false; KeepUnlocked quiet(s.access()); quiet.check(Why::start, 1); require(s.last().dropped == int64_t(wakeMains | wakeBattery) && s.last().runSeconds == -1 && s.last().items == 4, "What was only set to be sure was told as what locked"); } guard.session(7, true, 650000); guard.tick(650000); require(w.last().expected == (away | wakeMains | wakeBattery), "A screen saver nobody has set was told as one that locks"); w.people[one].program = true; guard.session(7, true, 660000); guard.tick(660000); require(w.last().expected == (away | wakeMains | wakeBattery | saver), "A screen saver that locks was not told"); w.people[one].saver = {}; w.rows.resize(3);
  guard.session(7, false, 700000); guard.tick(710000); require(w.rows.size() == 3, "A lock of a session that is not at the computer was written"); w.choice = true; guard.session(5, true, 720000); require(w.last().stage == 1 && w.last().format == int64_t(Why::signIn), "A sign-in was not followed"); guard.session(8, true, 720001); guard.session(6, true, 720002); require(w.last().format == int64_t(Why::signIn), "An unlock that changes nothing was written");
  w.choice = true; w.people[one].away = {}; w.plans[balanced] = {0, 0}; w.console = ""; guard.session(7, true, 800000); guard.tick(900000); require(w.last().stage == 4 && w.last().active == 1 && w.last().items == -1 && w.last().expected == 0, "A lock with nobody known at the computer was written wrongly");
  // Windows tells of a sign-in before the person's settings are there: looked at again, three times and no more.
  Windows late; late.people[one] = {false, Held(number(60)), {}}; late.choice = true; Watch none; Guard early(late.access(), none); early.start(1000); early.session(5, true, 2000); early.tick(3000); require(late.people[one].away == Held(number(60)), "A user who was not there was changed");
  late.people[one].loaded = true; early.tick(6999); require(late.locksByItself(), "It was looked at before its time"); early.tick(7000); ORDERED(late); require(!late.locksByItself() && late.last().active == 1, "A sign-in whose settings came a moment later was not followed");
  late.choice = false; late.people[one].loaded = false; early.chosen(8000); early.session(5, true, 9000); late.people[one].loaded = true; early.tick(14000); require(late.people[one].away == Held(number(60)), "A sign-in whose settings came a moment later did not get them back");
  Windows never; never.people[one].loaded = false; int asked = 0; auto counted = never.access(); counted.choice = [&] { ++asked; return std::optional(true); }; Guard patient(std::move(counted), none); patient.session(5, true, 0); for (uint64_t now = 0; now < 600000; now += 1000) patient.tick(now); require(asked == 4, "It was looked at without end");
}

// Host settings: the switch and its answer.
void settings() {
  const auto asked = [](const char* text) { return JsonParser::parse(text); };
  State on; on.on = true; on.user = true; State off; auto under = on; under.done = false;
  require(status(false, [] { return std::optional(true); }, [&] { return std::optional(on); }) == "{\"enabled\":null}", "Somebody who cannot read the private folder was told a choice");
  require(status(true, []() -> std::optional<bool> { return {}; }, [] { return std::optional(State{}); }) == "{\"enabled\":false,\"state\":\"off\"}" && status(true, []() -> std::optional<bool> { throw std::runtime_error("private"); }, [] { return std::optional<State>{}; }) == "{\"enabled\":false,\"state\":\"left\"}", "No choice was not off, or a record that cannot be read was called put back");
  require(status(true, [] { return std::optional(true); }, [&] { return std::optional(on); }) == "{\"enabled\":true,\"state\":\"on\"}" && status(true, [] { return std::optional(true); }, [] { return std::optional<State>{}; }) == "{\"enabled\":true,\"state\":\"refused\"}", "The choice and what became of it were not told");
  require(stateOf([]() -> std::optional<std::string> { return {}; }) == std::optional(State{}) && !stateOf([]() -> std::optional<std::string> { throw std::runtime_error("private"); }) && !stateOf([] { return std::optional<std::string>("{}"); }), "A record that cannot be read was an empty one");
  // The service needs a moment; the answer says what became of it. A service that was not told is not waited for.
  { std::vector<std::string> order; int looks = 0; const auto answer = rpc(asked(R"({"action":"setKeepUnlocked","enabled":true})"), [&](bool want) { order.push_back(want ? "on" : "off"); }, [&] { order.push_back("tell"); return true; }, [&]() -> std::optional<State> { ++looks; return looks < 3 ? off : looks < 5 ? under : on; }, [] { return true; });
    require(order == std::vector<std::string>{"on", "tell"} && looks == 5 && answer == "{\"ok\":true,\"keepUnlocked\":{\"enabled\":true,\"serviceTold\":true,\"state\":\"on\"}}", "The answer did not wait for the service"); }
  { int waits = 0; const auto answer = rpc(asked(R"({"action":"setKeepUnlocked","enabled":false})"), [](bool) {}, [] { return true; }, [&] { return std::optional(on); }, [&] { return ++waits < 4; }); require(waits == 4 && answer.find("\"state\":\"waiting\"") != std::string::npos, "The answer waited for ever, or said off before it was"); }
  { const auto answer = rpc(asked(R"({"action":"setKeepUnlocked","enabled":true})"), [](bool) {}, []() -> bool { throw std::runtime_error("private"); }, [&] { return std::optional(off); }, []() -> bool { throw std::runtime_error("waited"); }); require(answer == "{\"ok\":true,\"keepUnlocked\":{\"enabled\":true,\"serviceTold\":false,\"state\":\"waiting\"}}", "A service that is not there was misreported"); }
  { bool told = false, failed = false; try { (void)rpc(asked(R"({"action":"setKeepUnlocked","enabled":true})"), [](bool) { throw std::runtime_error("host_keep_unlocked_save_failed"); }, [&] { told = true; return true; }, [&] { return std::optional(off); }, [] { return false; }); } catch (const std::exception&) { failed = true; } require(failed && !told, "A choice that was not written was told"); }
  for (const char* wrong : {R"({"action":"setKeepUnlocked"})", R"({"action":"setKeepUnlocked","enabled":1})", R"({"action":"setKeepUnlocked","enabled":true,"extra":1})"}) { bool wrote = false, refused = false; try { (void)rpc(asked(wrong), [&](bool) { wrote = true; }, [] { return true; }, [&] { return std::optional(off); }, [] { return false; }); } catch (const std::runtime_error& error) { refused = std::string(error.what()) == "invalid_request"; } require(refused && !wrote, "A request that is not exactly a true or a false wrote a choice"); }
}

// The two files, in a folder of this test's own. Only an administrator can make a private one.
bool files() {
  const auto root = std::filesystem::current_path() / L".artifacts" / (L"keep-unlocked-qa-" + temporarySuffix()), folder = root / L"private", choice = folder / L"keep-unlocked.json", state = folder / L"keep-unlocked-state.json";
  struct Gone { std::filesystem::path root; ~Gone() { std::error_code ignored; std::filesystem::remove_all(root, ignored); } } gone{root};
  const auto fails = [](auto&& work) { try { work(); return false; } catch (...) { return true; } };
  require(!loadStateFile(state), "A Host without a private folder had something to put back"); std::filesystem::create_directories(folder);
  { std::ofstream file(choice, std::ios::binary); file << choiceBytes(true); } { std::ofstream file(state, std::ios::binary); file << stateJson(State{}); }
  require(!loadChoiceFile(choice) && fails([&] { (void)loadStateFile(state); }) && fails([&] { saveChoiceFile(choice, false); }) && fails([&] { saveStateFile(state, stateJson(State{})); }), "Files anybody could have planted were taken for the Host's own");
  for (const std::string wrong : {std::string(), choiceBytes(true) + "\n", std::string("{\"awake\":true}"), std::string("{\"unlocked\":1}")}) require(!choiceParse(wrong), "Bytes that are not the Host's line were a choice");
  require(choiceBytes(true) == "{\"unlocked\":true}" && choiceBytes(false) == "{\"unlocked\":false}" && choiceParse(choiceBytes(true)) == std::optional(true) && choiceParse(choiceBytes(false)) == std::optional(false), "The choice's two lines changed");
  if (!elevated()) return false;
  std::filesystem::remove(choice); std::filesystem::remove(state); secureDirectory(folder, false);
  require(!loadChoiceFile(choice) && !loadStateFile(state), "A missing file was something"); saveChoiceFile(choice, true); require(loadChoiceFile(choice) == std::optional(true), "The choice was not read back");
  Windows w; w.people[one].away = number(60); auto access = w.access(); access.load = [&] { return loadStateFile(state); }; access.save = [&](const std::string& bytes) { saveStateFile(state, bytes); w.file = bytes; };
  { KeepUnlocked keep(access); keep.check(Why::start, 1); } ORDERED(w); saveChoiceFile(choice, false); access.choice = [&] { return loadChoiceFile(choice); }; { KeepUnlocked keep(access); keep.check(Why::start, 2); }
  require(w.people[one].away == Held(number(60)) && trustedPrivateFile(state) && parseState(*loadStateFile(state)) == State{}, "Through the real files Windows was not put back"); require(fails([&] { saveStateFile(state, std::string(stateBytes + 1, ' ')); }), "A record too large to be read was written");
  // Host settings reads the record while the service replaces it.
  { const HANDLE reader = CreateFileW(state.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr); require(reader != INVALID_HANDLE_VALUE, "The record could not be opened"); std::thread away([reader] { Sleep(200); CloseHandle(reader); }); bool saved = true; try { saveStateFile(state, stateJson(w.kept())); } catch (...) { saved = false; } away.join(); require(saved && loadStateFile(state), "A record somebody was reading was not written"); }
  return true;
}

// This program, and every other one that is not the Host itself, cannot change how this computer locks.
void nothingReal() {
  for (const bool gone : {false, true}) { const auto access = nativeAccess(gone); require(!access.plan && !access.wake && !access.setWake && !access.usePlan && !access.user && !access.reach && !access.read && !access.write && !access.policies && !access.flush && !access.saverAsks && !access.choice && !access.choose && !access.load && !access.save && !access.record, "A test can reach Windows' own settings"); }
  for (const auto why : {Why::start, Why::choice, Why::signIn}) KeepUnlocked(nativeAccess()).check(why, 1);
  Watch watch; listen(watch); serviceGuard().start(1); serviceGuard().session(7, true, 2); serviceGuard().tick(5000); require(putBackForRemoval(), "An empty Windows had something to put back");
  const auto text = [](const std::filesystem::path& path) { std::ifstream file(path, std::ios::binary); return std::string(std::istreambuf_iterator<char>(file), {}); };
  const auto build = text(MULTITAP_HOST_CMAKE); size_t given = 0; for (size_t at = 0; (at = build.find("MULTITAP_HOST_PRODUCT", at)) != std::string::npos; ++at) ++given;
  require(given == 2 && build.find("target_compile_definitions(MultitapHost PRIVATE MULTITAP_HOST_PRODUCT=1)") != std::string::npos && build.find("target_compile_definitions(MultitapHostTool PRIVATE MULTITAP_HOST_PRODUCT=1)") != std::string::npos, "Another program than the Host was given the calls that change Windows");
  // Every one of those calls is inside the guarded part, and nowhere else in the Host.
  const auto native = text(std::filesystem::path(MULTITAP_KEEP_UNLOCKED_SOURCE) / "keep_unlocked_native.hpp"); const auto begins = native.rfind("#ifdef MULTITAP_HOST_PRODUCT"), ends = native.find("\n#else", begins); require(begins != std::string::npos && ends != std::string::npos, "The guarded part is gone");
  for (const char* call : {"PowerWriteACValueIndex(", "PowerWriteDCValueIndex(", "PowerSetActiveScheme(", "RegSetValueExW(", "RegDeleteValueW(", "RegLoadKeyW(", "PowerSettingRegisterNotification("}) { size_t count = 0; for (size_t at = 0; (at = native.find(call, at)) != std::string::npos; ++at) { ++count; require(at > begins && at < ends, "A call that changes Windows is outside the guarded part"); } require(count > 0, "The test does not fit the file"); }
  for (const auto& entry : std::filesystem::directory_iterator(MULTITAP_KEEP_UNLOCKED_SOURCE)) { const auto name = entry.path().filename().string(); if (!entry.is_regular_file() || name == "keep_unlocked_native.hpp" || name == "keep_unlocked_test.cpp") continue; const auto source = text(entry.path()); require(source.find("PowerWriteACValueIndex") == std::string::npos && source.find("PowerWriteDCValueIndex") == std::string::npos && source.find("PowerSetActiveScheme") == std::string::npos && source.find("L\"DelayLockInterval\"") == std::string::npos, "Another file changes how Windows locks"); }
}
}

int main() {
  try {
    values(); offByDefault(); onAndOff(); acrossStarts(); changedMeanwhile(); anotherUserAnotherPlan(); policies(); refusals(); removal(); service(); settings(); const bool real = files(); nothingReal();
    std::printf("keep unlocked: %lld checks, %s\n", checks, real ? "as an administrator (real private files written and read back)" : "not as an administrator (the private files' own way was not run)"); return 0;
  } catch (const std::exception& error) { std::fprintf(stderr, "keep unlocked test failed after %lld checks: %s\n", checks, error.what()); return 1; }
}
