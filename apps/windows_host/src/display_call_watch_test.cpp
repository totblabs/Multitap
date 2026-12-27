// display-watch-v1 (display_call_watch.hpp): a call of Windows' display part that stands is told while it stands, by a
// thread that needs nothing of it, and once more when it comes back. Substituted displays and a pipe of this process:
// nothing here reads or changes this PC's displays.
#include "display_call_marks.hpp"
#include "display_v2_rpc.hpp"
#include "pipe_packet.hpp"
#include "stream_prepare_diagnostics.hpp"
#include "../tests/display-v2-world.hpp"
#include <iostream>
#include <latch>
using namespace host;
namespace {
using namespace v2world;
int checks = 0;
void require(bool ok, const std::string& message) { if (!ok) throw std::runtime_error(message); ++checks; }

struct Row { DisplayCall call; DisplayPhase phase; bool back; uint32_t ms; std::string session; };
class Rows {
 public:
  DisplayCallWatch::Write write() {
    return [this](const std::string& session, uint32_t record) {
      std::lock_guard<std::mutex> lock(mutex_);
      rows_.push_back({DisplayCall(record & 31u), DisplayPhase(record >> 5 & 3u), displayCallCameBack(record), record >> 8, session});
      changed_.notify_all();
    };
  }
  std::vector<Row> now() { std::lock_guard<std::mutex> lock(mutex_); return rows_; }
  // Waits for `count` rows; fewer after `limit` are what came.
  std::vector<Row> wait(size_t count, std::chrono::milliseconds limit = std::chrono::seconds(5)) {
    std::unique_lock<std::mutex> lock(mutex_); changed_.wait_for(lock, limit, [&] { return rows_.size() >= count; }); return rows_;
  }
 private:
  std::mutex mutex_; std::condition_variable changed_; std::vector<Row> rows_;
};
std::string told(const std::vector<Row>& rows) {
  std::string text;
  for (const auto& row : rows) text += (text.empty() ? "" : ", ") + std::to_string(uint32_t(row.call)) + (row.back ? " back " : " stands ") + std::to_string(row.ms) + " ms in " + std::to_string(uint32_t(row.phase));
  return text.empty() ? "nothing" : text;
}

// The record, and that it is a failure only while the call stands.
void record() {
  const auto stands = displayCallRecord(DisplayCall::apply, DisplayPhase::ending, false, 3000), back = displayCallRecord(DisplayCall::apply, DisplayPhase::ending, true, 10204);
  require(stands == (11u | 2u << 5 | 3000u << 8) && back == (11u | 2u << 5 | 1u << 7 | 10204u << 8), "the record's fields moved");
  require(!displayCallCameBack(stands) && displayCallCameBack(back) && displayCallRecord(DisplayCall::monitors, DisplayPhase::ending, true, UINT64_MAX) >> 8 == 0xffffffu, "a long call wrapped");
  require(!streamObservationOk(displayCallStage, stands) && streamObservationOk(displayCallStage, back), "a call that stands reads as an ordinary observation, or one that came back as a failure");
  const auto seen = streamPreparationObservation(JsonParser::parse(streamPreparationPacket("stream-1", displayCallStage, 0xffffffffu)), "stream-1");
  require(seen && seen->first == displayCallStage && seen->second == 0xffffffffu, "the service does not read the record it is sent");
}

void quick() {
  Rows rows; DisplayCallWatch watch(rows.write(), 60);
  watch.session("s");
  for (int i = 0; i < 2000; ++i) watch.in(DisplayCall::query, [] {});
  // Short calls one after another for longer than the limit: none of them stood.
  const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
  while (std::chrono::steady_clock::now() < until) watch.in(DisplayCall::query, [] { std::this_thread::sleep_for(std::chrono::milliseconds(5)); });
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  require(rows.now().empty(), "calls that came back at once were told: " + told(rows.now()));
}

// The row of a call that stands is there before the call is back; a call after it is measured from its own start.
void stands() {
  Rows rows; DisplayCallWatch watch(rows.write(), 60);
  watch.session("s"); watch.phase(DisplayPhase::ending);
  for (int turn = 0; turn < 3; ++turn) {
    const size_t had = rows.now().size();
    std::vector<Row> during;
    const int value = watch.in(DisplayCall::apply, [&] { during = rows.wait(had + 1); return 7; });
    require(value == 7 && during.size() == had + 1 && !during.back().back && during.back().call == DisplayCall::apply && during.back().phase == DisplayPhase::ending && during.back().ms >= 60 && during.back().session == "s",
      "a call that stood was not told while it stood: " + told(during));
    const auto after = rows.now();
    require(after.size() == had + 2 && after.back().back && after.back().call == DisplayCall::apply && after.back().ms >= during.back().ms, "a call that came back was not told, or not after the first row: " + told(after));
    watch.in(DisplayCall::query, [] {});
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    require(rows.now().size() == had + 2, "a quick call after it was told: " + told(rows.now()));
  }
  // A call that ends by an exception came back too, and its mark is gone.
  bool thrown = false;
  try { watch.in(DisplayCall::size, []() -> int { throw std::runtime_error("refused"); }); } catch (const std::runtime_error&) { thrown = true; }
  std::this_thread::sleep_for(std::chrono::milliseconds(120));
  require(thrown && rows.now().size() == 6, "a call that threw was lost, or stayed marked: " + told(rows.now()));
}

// Several threads: each of its own calls is told, and one more than there is room for runs unmarked.
void several() {
  Rows rows; DisplayCallWatch watch(rows.write(), 80);
  watch.session("s"); watch.phase(DisplayPhase::running);
  std::latch in(5); std::atomic<bool> go{false}; std::vector<std::thread> threads;
  for (int i = 0; i < 5; ++i) threads.emplace_back([&, i] { watch.in(i == 0 ? DisplayCall::scaleWrite : DisplayCall::query, [&] { in.count_down(); while (!go) std::this_thread::sleep_for(std::chrono::milliseconds(2)); }); });
  in.wait();
  const auto standing = rows.wait(4); std::this_thread::sleep_for(std::chrono::milliseconds(60));
  const bool four = rows.now().size() == 4;
  go = true; for (auto& thread : threads) thread.join();
  const auto all = rows.now();
  require(four && standing.size() == 4 && all.size() == 8 && std::count_if(all.begin(), all.end(), [](const Row& row) { return row.back; }) == 4, "calls of several threads: " + told(all));
  require(std::all_of(all.begin(), all.end(), [](const Row& row) { return row.phase == DisplayPhase::running; }), "the phase of a call is not the one it began in");
}

// A worker that only recovers or reads has one answer to give: nothing else may come out of its pipe.
void withoutSession() {
  Rows rows; DisplayCallWatch watch(rows.write(), 40);
  watch.in(DisplayCall::apply, [] { std::this_thread::sleep_for(std::chrono::milliseconds(120)); });
  require(rows.now().empty(), "a worker without a stream wrote a record: " + told(rows.now()));
}

// A PC that slept in the middle of a call: the clock counts what Windows was awake.
std::atomic<uint64_t> awake{1000};
void sleptThrough() {
  Rows rows; DisplayCallWatch watch(rows.write(), 50, [] { return awake.load(); });
  watch.session("s");
  watch.in(DisplayCall::query, [] { std::this_thread::sleep_for(std::chrono::milliseconds(200)); awake += 49; });
  require(rows.now().empty(), "a call that Windows slept through was told: " + told(rows.now()));
  watch.in(DisplayCall::query, [&] { awake += 50; (void)rows.wait(1); });
  const auto all = rows.now();
  require(all.size() == 2 && !all[0].back && all[0].ms == 50 && all[1].back, "a call that took its time awake was not told: " + told(all));
}

// Every function of both accesses names the call it makes.
void everyCall() {
  Rows rows; DisplayCallWatch watch(rows.write(), 25);
  watch.session("s");
  const auto slow = [] { std::this_thread::sleep_for(std::chrono::milliseconds(60)); };
  DisplayV2Access plain;
  plain.query = [&] { slow(); return NativeCcdData{}; };
  plain.configure = [&](const NativeCcdData&, UINT32) { slow(); return LONG(ERROR_SUCCESS); };
  plain.owned = [&] { slow(); return std::vector<NativeDisplayTarget>{}; };
  plain.restoreOwned = plain.owned;
  plain.resize = [&](const std::string&, DWORD, DWORD) { slow(); return std::optional<std::vector<NativeDisplayTarget>>{}; };
  plain.sizes = [&](std::span<const DisplayV2Output>) { slow(); return std::optional<std::vector<NativeDisplayTarget>>{}; };
  plain.count = [&](size_t) { slow(); return std::optional<std::vector<NativeDisplayTarget>>{}; };
  plain.eligible = [&] { slow(); return true; };
  plain.store.load = [&] { slow(); return std::optional<std::string>{"kept"}; };
  plain.store.save = [&](const std::string&) { slow(); return true; };
  plain.store.remove = [&] { slow(); return true; };
  plain.store.discard = [&] { slow(); };
  const auto access = watchedDisplayAccess(plain, watch);
  DisplayScaleAccess scale;
  scale.find = [&](const std::wstring&) { slow(); return std::optional<DisplayScaleTarget>{}; };
  scale.read = [&](const DisplayScaleTarget&) { slow(); return std::optional<DisplayScaleRange>{}; };
  scale.write = [&](const DisplayScaleTarget&, int) { slow(); return true; };
  const auto scaled = watchedScaleAccess(scale, watch);
  const std::vector<std::pair<const char*, std::pair<DisplayCall, std::function<void()>>>> calls{
    {"query", {DisplayCall::query, [&] { (void)access.query(); }}},
    {"validate", {DisplayCall::validate, [&] { (void)access.configure({}, SDC_VALIDATE | SDC_USE_SUPPLIED_DISPLAY_CONFIG); }}},
    {"apply", {DisplayCall::apply, [&] { (void)access.configure({}, SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG); }}},
    {"owned", {DisplayCall::outputs, [&] { (void)access.owned(); }}},
    {"restoreOwned", {DisplayCall::outputs, [&] { (void)access.restoreOwned(); }}},
    {"resize", {DisplayCall::size, [&] { (void)access.resize("0", 1, 1); }}},
    {"sizes", {DisplayCall::size, [&] { (void)access.sizes({}); }}},
    {"count", {DisplayCall::size, [&] { (void)access.count(1); }}},
    {"eligible", {DisplayCall::desktop, [&] { (void)access.eligible(); }}},
    {"load", {DisplayCall::state, [&] { require(access.store.load() == std::optional<std::string>("kept"), "a marked function lost its result"); }}},
    {"save", {DisplayCall::state, [&] { (void)access.store.save("x"); }}},
    {"remove", {DisplayCall::state, [&] { (void)access.store.remove(); }}},
    {"discard", {DisplayCall::state, [&] { access.store.discard(); }}},
    {"find", {DisplayCall::scaleRead, [&] { (void)scaled.find(L""); }}},
    {"read", {DisplayCall::scaleRead, [&] { (void)scaled.read({}); }}},
    {"write", {DisplayCall::scaleWrite, [&] { (void)scaled.write({}, 0); }}}};
  for (const auto& [name, call] : calls) {
    const size_t had = rows.now().size(); call.second(); const auto all = rows.now();
    require(all.size() == had + 2 && all[had].call == call.first && !all[had].back && all[had + 1].call == call.first && all[had + 1].back, std::string(name) + " is not told as its own call: " + told(all));
  }
  // What an access does not have stays absent: its caller asks for that.
  const auto empty = watchedDisplayAccess(DisplayV2Access{}, watch);
  require(!empty.query && !empty.configure && !empty.resize && !empty.sizes && !empty.count && !empty.restoreOwned && empty.eligible && empty.eligible(), "an absent function became one that can be called");
}

// The field case, on the substituted displays: a stream's end whose change back to the monitor stands. The record names it,
// comes while it stands, and the restore itself is what it was.
void restoreThatStands() {
  for (const UINT32 step : {UINT32(SDC_APPLY), UINT32(0)}) {
    Rows rows; DisplayCallWatch watch(rows.write(), 60);
    watch.session("s");
    World w; Memory m; bool ending = false; std::vector<Row> during;
    auto plain = worldAccess(w, m, true); plain.hidden = [](LUID) { return true; };
    const auto stand = [&](bool here) { if (here && ending && during.empty()) during = rows.wait(1); };
    plain.configure = [&, step, configure = plain.configure](const NativeCcdData& ccd, UINT32 flags) { stand((flags & step) != 0); return configure(ccd, flags); };
    plain.query = [&, step, query = plain.query] { stand(!step); return query(); };
    DisplaySessionV2 session(watchedDisplayAccess(std::move(plain), watch));
    require(session.start("s", 1280, 720, true, deadline(w)).ok, "the substituted stream did not start");
    require(rows.now().empty(), "an ordinary start was told: " + told(rows.now()));
    ending = true; watch.phase(DisplayPhase::ending);
    require(session.restore().outcome == DisplayV2Outcome::restored, "the restore under the watch is another one");
    requireOriginal(w, false, "the restore under the watch left another layout");
    const auto all = rows.now(); const auto call = step ? DisplayCall::apply : DisplayCall::query;
    require(during.size() == 1 && during[0].call == call && !during[0].back && during[0].phase == DisplayPhase::ending, "the call that stood is not the one that was told: " + told(during));
    require(all.size() == 2 && all[1].call == call && all[1].back, "the restore was told as more than the one call: " + told(all));
  }
}

// The product's pipe: the record is read at the service's end while the worker's own thread stands, also at a stream's end when the
// worker's stop flag is set already, and before the packet with which the worker reports the stop.
void overThePipe() {
  const auto name = L"\\\\.\\pipe\\MultitapHost.Watch.QA." + std::to_wstring(GetCurrentProcessId());
  WinHandle service(CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 65536, 65536, 0, nullptr));
  require(service.value != INVALID_HANDLE_VALUE, "no test pipe");
  WinHandle worker(CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr));
  require(worker.value != INVALID_HANDLE_VALUE, "no worker end of the test pipe");
  std::mutex writing; const std::atomic<bool> open{false};
  std::atomic<bool> release{false};
  std::thread ending([&] {
    DisplayCallWatch watch([&](const std::string& session, uint32_t value) { const auto packet = streamPreparationPacket(session, displayCallStage, value); (void)pipePacket(worker.value, true, {packet.begin(), packet.end()}, open, writing, nullptr, std::chrono::seconds(2)); }, 60);
    watch.session("stream-1"); watch.phase(DisplayPhase::ending);
    watch.in(DisplayCall::apply, [&] { while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(2)); });
    const std::string stopped = "{\"type\":\"worker.session.stopped\"}"; (void)pipePacket(worker.value, true, {stopped.begin(), stopped.end()}, open, writing);
  });
  std::vector<Json> seen; bool text = false; std::vector<uint8_t> bytes;
  const auto next = [&] { if (readPipePacket(service.value, text, bytes, open, std::chrono::seconds(5)) && text) seen.push_back(JsonParser::parse(std::string(bytes.begin(), bytes.end()))); };
  next(); const bool whileItStood = seen.size() == 1 && !release;
  release = true; next(); next(); ending.join();
  require(whileItStood && seen.size() == 3, "the service read no record while the worker stood");
  const auto first = streamPreparationObservation(seen[0], "stream-1"), second = streamPreparationObservation(seen[1], "stream-1");
  require(first && second && first->first == displayCallStage && !displayCallCameBack(first->second) && displayCallCameBack(second->second) && (first->second & 31u) == uint32_t(DisplayCall::apply), "the records are not the call that stood");
  require(seen[2].get("type").string() == "worker.session.stopped", "the stop was reported before the call had come back");
}
}  // namespace

int main() {
  try {
    record(); quick(); stands(); several(); withoutSession(); sleptThrough(); everyCall(); restoreThatStands(); overThePipe();
    std::cout << "display call watch: " << checks << " checks passed\n";
    return 0;
  } catch (const std::exception& error) { std::cerr << "display call watch check failed: " << error.what() << "\n"; return 1; }
}
