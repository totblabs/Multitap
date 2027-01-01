#pragma once
// Things Windows wrote down by itself (live_report.hpp: its reports about itself, crash_report.hpp: the ends of programs),
// each told to the server once, whatever fails in between: a row is on the disk before it is remembered as told, and what
// was told is kept over a new start and an update.
#include "native_display_journal.hpp"
#include "process_exit_record.hpp"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace host {
// What was told, each as a number that stands for it.
using ToldIds = std::set<uint64_t>;
// One look tells no more than this; what is left comes with the next one.
inline constexpr size_t toldAtOnce = 10;
// The newest are looked at, so the Host's own list of what it told is no longer than this either.
inline constexpr size_t toldMost = 500;
// A first look goes back this far.
inline constexpr uint64_t toldDays = 30;

// A Host that has told none yet, or lost its list: the ten newest of the last 30 days are news to it, and all the others
// count as told. `items`: newest first, each with its `id` and when it was `written` (a FILETIME).
// (`quiet`: what gets no row takes no place among the ten.)
template <class Item> ToldIds toldBefore(const std::vector<Item>& items, uint64_t now, const std::function<bool(const Item&)>& quiet = {}) {
  constexpr uint64_t days = toldDays * 86400 * 10000000; ToldIds news, before;
  for (const auto& item : items) if (!news.count(item.id)) (news.size() < toldAtOnce && !(quiet && quiet(item)) && item.written + days >= now ? news : before).insert(item.id);
  return before;
}
// The list of what was told: one line in the Host's private folder (SYSTEM and Administrators only),
// {"schema":1,"told":["0123456789abcdef"]}. A file that is missing, not the Host's own, or not exactly what the Host
// writes is no list: what holds for a Host that told none holds again.
inline std::string toldBytes(const ToldIds& told) {
  std::string line;
  for (const auto id : told) { char text[24]{}; sprintf_s(text, "%s\"%016llx\"", line.empty() ? "" : ",", static_cast<unsigned long long>(id)); line += text; }
  return "{\"schema\":1,\"told\":[" + line + "]}";
}
inline std::optional<ToldIds> parseToldIds(const std::string& bytes) {
  try {
    ToldIds told; const auto line = JsonParser::parse(bytes);
    for (const auto& id : std::get<Json::Array>(line.get("told").value)) told.insert(std::stoull(id.string(), nullptr, 16));
    return toldBytes(told) == bytes ? std::optional(told) : std::nullopt;
  } catch (...) { return std::nullopt; }
}
inline std::optional<ToldIds> loadToldIds(const std::filesystem::path& path) {
  try { const auto bytes = readNativeJournalFile(path, trustedPrivateFile, 16384); return bytes ? parseToldIds(*bytes) : std::nullopt; } catch (...) { return std::nullopt; }
}
// Throws when the file was not written; what was there before is then still there.
inline void saveToldIds(const std::filesystem::path& path, const ToldIds& told) {
  const auto bytes = toldBytes(told);
  if (!trustedPrivateFile(path.parent_path()) || !writePrivateFile(path, bytes.data(), DWORD(bytes.size()))) throw std::runtime_error("told_list_save_failed");
}
// Whether the service stops: whatever may take long asks it again and again.
using ToldStopping = std::function<bool()>;
// What a look works with (the tests put their own in).
template <class Item, class Report> struct ToldOnceAccess {
  // The server leaves out what is older than the registration, so a Host tells nothing before it has one.
  std::function<bool()> registered;
  // What is there, newest first. nullopt: it cannot be read now.
  std::function<std::optional<std::vector<Item>>(const ToldStopping&)> files;
  std::function<std::optional<Report>(const Item&)> read;
  // False: the row did not get to the disk. It is told again at the next look.
  std::function<bool(const Report&)> tell;
  std::function<std::optional<ToldIds>()> load;
  std::function<void(const ToldIds&)> save;
  // (Optional.) True: this one gets no row of its own, and is remembered like one that was told.
  std::function<bool(const Item&)> quiet = {};
};
inline bool hostIsRegistered() { std::error_code error; return std::filesystem::exists(credentialPath(), error); }
// Runs what records a row and waits until that row is on the disk.
template <class Record> bool toldToJournal(Record&& record) {
  auto& journal = hostLogWriter(); const auto lost = journal.lost();
  record();
  return journal.written(hostLogStopMs) && journal.lost() == lost;
}
template <class Item, class Report> class ToldOnceWatch {
 public:
  explicit ToldOnceWatch(ToldOnceAccess<Item, Report> access) : access_(std::move(access)) {}
  // Tells what is new, then remembers it. An item that is no report (yet) or cannot be read now is looked at again the
  // next time. Throws when the list was not saved: the next look tries that again, and tells nothing twice meanwhile.
  // False: there was nothing to look at yet, or it could not be read.
  bool look(const ToldStopping& stopping) {
    if (!access_.registered()) return false;
    const auto files = access_.files(stopping); if (!files) return false;
    if (!told_) { saved_ = access_.load(); told_ = saved_ ? *saved_ : toldBefore(*files, serviceRunUtcNow(), access_.quiet); }
    ToldIds here; size_t said = 0;
    for (const auto& file : *files) {
      here.insert(file.id);
      if (told_->count(file.id)) continue;
      if (access_.quiet && access_.quiet(file)) { told_->insert(file.id); continue; }
      if (said == toldAtOnce || stopping()) continue;
      const auto report = access_.read(file);
      if (report && access_.tell(*report)) { told_->insert(file.id); ++said; }
    }
    // Windows and disk cleanups remove old ones.
    std::erase_if(*told_, [&](uint64_t id) { return !here.count(id); });
    if (told_ != saved_) { access_.save(*told_); saved_ = told_; }
    return true;
  }
 private:
  ToldOnceAccess<Item, Report> access_; std::optional<ToldIds> told_, saved_;
};
// Looks when the start is long over, then again and again, on a thread of its own that the service joins before it says
// that it stopped. `asked` (optional, an auto-reset event that outlives this object): something has just happened, and
// Windows may take a moment to write it down: looks follow after each of the waits in `after`. A question that comes
// before they are over neither puts off the next one nor brings it forward: the same looks follow once more then.
template <class Item, class Report> class ToldOnceReporter {
 public:
  using Wait = std::chrono::milliseconds;
  ToldOnceReporter(ToldOnceAccess<Item, Report> access, Wait first, Wait every, HANDLE asked = nullptr, std::vector<Wait> after = {})
      : stop_(CreateEventW(nullptr, TRUE, FALSE, nullptr)), thread_([this, watch = ToldOnceWatch<Item, Report>(std::move(access)), first, every, asked, after = std::move(after)]() mutable {
          const HANDLE events[]{stop_, asked};
          const auto now = [] { return Wait(GetTickCount64()); };
          // `step`: which of the looks after a question comes next, from 1; 0 when none is open.
          Wait due = now() + first; size_t step = 0; bool again = false;
          const auto question = [&] { if (after.empty()) return; due = std::min(due, now() + after[0]); step = 1; };
          while (stop_) {
            const DWORD woke = WaitForMultipleObjects(asked ? 2 : 1, events, FALSE, DWORD(std::max(Wait(0), due - now()).count()));
            if (woke == WAIT_OBJECT_0 + 1) { if (step) again = true; else question(); continue; }
            if (woke != WAIT_TIMEOUT) break;
            bool looked = false; try { looked = watch.look([&] { return WaitForSingleObject(stop_, 0) == WAIT_OBJECT_0; }); } catch (...) {}
            if (step && step < after.size()) { due = now() + after[step++]; continue; }
            due = now() + (looked ? every : std::min(every, Wait(std::chrono::minutes(10)))); step = 0;
            if (std::exchange(again, false)) question();
          }
        }) {}
  ~ToldOnceReporter() { if (stop_) SetEvent(stop_); if (thread_.joinable()) thread_.join(); if (stop_) CloseHandle(stop_); }
  ToldOnceReporter(const ToldOnceReporter&) = delete; ToldOnceReporter& operator=(const ToldOnceReporter&) = delete;
 private:
  HANDLE stop_; std::thread thread_;
};
}
