#pragma once
// hostAction 303 (live-report-v1): what Windows noted about itself while it went on running. When its graphics side, or
// a lock inside its kernel, stands still for too long, Windows writes a "live kernel report" into
// Windows\LiveKernelReports and carries on, or tries to. After a screen that never came back, or a PC that would neither
// restart nor shut down, there may be nothing else: our own records say where the Host stood, this one what Windows
// knew. Only administrators can read that folder; this service runs as SYSTEM. One record per report:
//   stage 1, cause    the kind: its place in liveReportKinds from 1, 0 another one
//   win32             the report's code, numbered like those of blue screens: 0x141 the graphics engine did not answer in
//                     time, 0x1CC a lock of the kernel was held too long. From the dump's own header, never from its name
//   reportUtc         when Windows wrote it, UTC in seconds since 1970
//   reportAgeSeconds  how long before this record that was
//   started           Windows has been started since. Both are absent when the report lies ahead of the clock: that was
//                     set since, and nobody can tell
// No path or name, nothing else of the content and none of the code's parameters is recorded.
#include "native_display_journal.hpp"
#include "process_exit_record.hpp"
#include <chrono>
#include <cstring>
#include <filesystem>
#include <functional>
#include <optional>
#include <set>
#include <thread>
#include <vector>

namespace host {
inline constexpr uint32_t liveReportAction = 303;
// The numbers are in the records: a new kind only at the end.
inline constexpr const wchar_t* liveReportKinds[]{L"WATCHDOG", L"ResourceTimeout", L"PoW32kWatchdog", L"USBXHCI", L"USBHUB3", L"NDIS"};
// One look tells no more than this; what is left comes with the next one.
inline constexpr size_t liveReportsAtOnce = 10;
// The newest files are looked at, so the Host's own list of what it told is no longer than this either.
inline constexpr size_t liveReportsMost = 500;

// A file of the folder that was not opened yet. `id` stands for its name, `written` is a FILETIME.
struct LiveReportFile { std::filesystem::path path; uint64_t id = 0, written = 0; uint32_t kind = 0; };
struct LiveReport { uint32_t kind = 0, code = 0; uint64_t written = 0; };
using LiveReportIds = std::set<uint64_t>;

// "WATCHDOG-20261227-0131.dmp", "WATCHDOG-20261227-0131-1.dmp": the kind stands before the date.
inline uint32_t liveReportKind(const std::wstring& name) {
  for (uint32_t n = 0; n < std::size(liveReportKinds); ++n) {
    const size_t length = wcslen(liveReportKinds[n]);
    if (name.size() > length && name[length] == L'-' && !_wcsnicmp(name.c_str(), liveReportKinds[n], length)) return n + 1;
  }
  return 0;
}
// Windows may keep one report twice under one name, whole in the folder itself and a short one in the folder of its
// kind. The name alone says that they are the same. (FNV-1a, small letters.)
inline uint64_t liveReportId(const std::wstring& name) {
  uint64_t id = 14695981039346656037ull;
  for (const wchar_t letter : name) id = (id ^ towlower(letter)) * 1099511628211ull;
  return id;
}
// The dumps in the folder and in the folders in it, newest first. No such folder is the normal case and an empty answer.
// nullopt: it cannot be read now.
inline std::optional<std::vector<LiveReportFile>> listLiveReports(const std::filesystem::path& folder) {
  std::vector<LiveReportFile> files; std::vector<std::filesystem::path> folders{folder};
  for (size_t n = 0; n < folders.size(); ++n) {
    const auto here = folders[n]; WIN32_FIND_DATAW entry{};
    const HANDLE find = FindFirstFileExW((here / L"*").c_str(), FindExInfoBasic, &entry, FindExSearchNameMatch, nullptr, 0);
    if (find == INVALID_HANDLE_VALUE) { const DWORD error = GetLastError(); if (error == ERROR_PATH_NOT_FOUND || error == ERROR_FILE_NOT_FOUND) continue; return std::nullopt; }
    do {
      const std::wstring name = entry.cFileName;
      if (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { if (!n && name != L"." && name != L"..") folders.push_back(here / name); }
      else if (name.size() > 4 && !_wcsicmp(name.c_str() + name.size() - 4, L".dmp"))
        files.push_back({here / name, liveReportId(name), (uint64_t(entry.ftLastWriteTime.dwHighDateTime) << 32) | entry.ftLastWriteTime.dwLowDateTime, liveReportKind(name)});
    } while (FindNextFileW(find, &entry));
    const DWORD error = GetLastError(); FindClose(find); if (error != ERROR_NO_MORE_FILES) return std::nullopt;
  }
  std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.written > b.written; });
  if (files.size() > liveReportsMost) files.resize(liveReportsMost);
  return files;
}
// The first bytes of a 64-bit kernel dump (DUMP_HEADER64): "PAGE", "DU64", and the code at 0x38. Windows may still be
// writing the rest, so the file is opened beside every other use of it. nullopt: no such dump, or not yet.
inline std::optional<LiveReport> readLiveReport(const LiveReportFile& file) {
  const WinHandle dump(CreateFileW(file.path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (dump.value == INVALID_HANDLE_VALUE) return std::nullopt;
  char header[0x3c]{}; DWORD read = 0; FILETIME written{}; uint32_t code = 0;
  if (!ReadFile(dump.value, header, sizeof(header), &read, nullptr) || read != sizeof(header) || std::memcmp(header, "PAGEDU64", 8) || !GetFileTime(dump.value, nullptr, nullptr, &written)) return std::nullopt;
  std::memcpy(&code, header + 0x38, sizeof(code));
  if (!code) return std::nullopt;
  return LiveReport{file.kind, code, (uint64_t(written.dwHighDateTime) << 32) | written.dwLowDateTime};
}
// A Host that has told none yet, or lost its list: the ten newest reports of the last 30 days are news to it, and all the
// others count as told.
inline LiveReportIds liveReportsBefore(const std::vector<LiveReportFile>& files, uint64_t now) {
  constexpr uint64_t days = 30ull * 86400 * 10000000; LiveReportIds news, before;
  for (const auto& file : files) if (!news.count(file.id)) (news.size() < liveReportsAtOnce && file.written + days >= now ? news : before).insert(file.id);
  return before;
}
template <class Sink> void emitLiveReport(const LiveReport& report, uint64_t now, uint64_t uptimeMs, Sink&& sink) noexcept {
  using Values = std::initializer_list<std::pair<const char*, int64_t>>;
  // (What is below zero is left out of the row.)
  const auto age = int64_t(now - report.written);
  try {
    sink(Values{{"action", liveReportAction}, {"stage", 1}, {"cause", report.kind}, {"win32", report.code}, {"reportUtc", int64_t(report.written / 10000000) - 11644473600ll},
      {"reportAgeSeconds", age < 0 ? -1 : age / 10000000}, {"started", age < 0 ? -1 : age / 10000 > int64_t(uptimeMs)}, {"ok", false}});
  } catch (...) {}
}
// The reports that were told, so that neither a new start nor an update tells them again: one line in the Host's private
// folder (SYSTEM and Administrators only), {"schema":1,"told":["0123456789abcdef"]}. A file that is missing, not the
// Host's own, or not exactly what the Host writes is no list: what holds for a Host that told none holds again.
inline std::string liveReportBytes(const LiveReportIds& told) {
  std::string line;
  for (const auto id : told) { char text[24]{}; sprintf_s(text, "%s\"%016llx\"", line.empty() ? "" : ",", static_cast<unsigned long long>(id)); line += text; }
  return "{\"schema\":1,\"told\":[" + line + "]}";
}
inline std::optional<LiveReportIds> parseLiveReportIds(const std::string& bytes) {
  try {
    LiveReportIds told; const auto line = JsonParser::parse(bytes);
    for (const auto& id : std::get<Json::Array>(line.get("told").value)) told.insert(std::stoull(id.string(), nullptr, 16));
    return liveReportBytes(told) == bytes ? std::optional(told) : std::nullopt;
  } catch (...) { return std::nullopt; }
}
inline std::optional<LiveReportIds> loadLiveReportIds(const std::filesystem::path& path) {
  try { const auto bytes = readNativeJournalFile(path, trustedPrivateFile, 16384); return bytes ? parseLiveReportIds(*bytes) : std::nullopt; } catch (...) { return std::nullopt; }
}
// Throws when the file was not written; what was there before is then still there.
inline void saveLiveReportIds(const std::filesystem::path& path, const LiveReportIds& told) {
  const auto bytes = liveReportBytes(told);
  if (!trustedPrivateFile(path.parent_path()) || !writePrivateFile(path, bytes.data(), DWORD(bytes.size()))) throw std::runtime_error("live_reports_save_failed");
}
// What a look works with (live_report_test.cpp puts its own in).
struct LiveReportAccess {
  // The server leaves out what is older than the registration, so a Host tells nothing before it has one.
  std::function<bool()> registered;
  std::function<std::optional<std::vector<LiveReportFile>>()> files;
  std::function<std::optional<LiveReport>(const LiveReportFile&)> read;
  // False: the row did not get to the disk. The report is told again at the next look.
  std::function<bool(const LiveReport&)> tell;
  std::function<std::optional<LiveReportIds>()> load;
  std::function<void(const LiveReportIds&)> save;
};
// The real folder, journal and file. (Windows writes its reports elsewhere only where an administrator set
// LiveKernelReportsPath in CrashControl\LiveKernelReports; the Host does not follow that.)
inline LiveReportAccess liveReportAccess() {
  const auto path = machineDirectory() / L"private" / L"live-reports.json";
  return {[] { std::error_code error; return std::filesystem::exists(credentialPath(), error); },
    [] { wchar_t windows[MAX_PATH]{}; const UINT length = GetWindowsDirectoryW(windows, MAX_PATH); return length && length < MAX_PATH ? listLiveReports(std::filesystem::path(windows) / L"LiveKernelReports") : std::nullopt; },
    readLiveReport,
    [](const LiveReport& report) {
      auto& journal = hostLogWriter(); const auto lost = journal.lost();
      emitLiveReport(report, serviceRunUtcNow(), GetTickCount64(), [](auto values) { recordHostEvent("hostAction", values); });
      return journal.written(hostLogStopMs) && journal.lost() == lost;
    },
    [path] { return loadLiveReportIds(path); }, [path](const LiveReportIds& told) { saveLiveReportIds(path, told); }};
}
class LiveReportWatch {
 public:
  explicit LiveReportWatch(LiveReportAccess access) : access_(std::move(access)) {}
  // Tells what is new, then remembers it. A file that is no report (yet) or cannot be opened now is looked at again the
  // next time. Throws when the list was not saved: the next look tries that again, and tells nothing twice meanwhile.
  void look(const std::function<bool()>& stopping) {
    if (!access_.registered()) return;
    const auto files = access_.files(); if (!files) return;
    if (!told_) { saved_ = access_.load(); told_ = saved_ ? *saved_ : liveReportsBefore(*files, serviceRunUtcNow()); }
    LiveReportIds here; size_t said = 0;
    for (const auto& file : *files) {
      here.insert(file.id);
      if (said == liveReportsAtOnce || told_->count(file.id) || stopping()) continue;
      const auto report = access_.read(file);
      if (report && access_.tell(*report)) { told_->insert(file.id); ++said; }
    }
    // Windows and disk cleanups remove old reports.
    std::erase_if(*told_, [&](uint64_t id) { return !here.count(id); });
    if (told_ != saved_) { access_.save(*told_); saved_ = told_; }
  }
 private:
  LiveReportAccess access_; std::optional<LiveReportIds> told_, saved_;
};
// Looks when the start is long over, then every ten minutes. The service joins this thread before it says that it stopped.
class LiveReportReporter {
 public:
  explicit LiveReportReporter(LiveReportAccess access = liveReportAccess(), std::chrono::milliseconds first = std::chrono::minutes(2), std::chrono::milliseconds every = std::chrono::minutes(10))
      : stop_(CreateEventW(nullptr, TRUE, FALSE, nullptr)), thread_([this, watch = LiveReportWatch(std::move(access)), first, every]() mutable {
          const auto stopped = [this](std::chrono::milliseconds wait) { return !stop_ || WaitForSingleObject(stop_, DWORD(wait.count())) == WAIT_OBJECT_0; };
          for (auto wait = first; !stopped(wait); wait = every) try { watch.look([&] { return stopped(std::chrono::milliseconds(0)); }); } catch (...) {}
        }) {}
  ~LiveReportReporter() { if (stop_) SetEvent(stop_); if (thread_.joinable()) thread_.join(); if (stop_) CloseHandle(stop_); }
  LiveReportReporter(const LiveReportReporter&) = delete; LiveReportReporter& operator=(const LiveReportReporter&) = delete;
 private:
  HANDLE stop_; std::thread thread_;
};
}
