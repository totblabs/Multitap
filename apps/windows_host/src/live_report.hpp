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
#include "told_once.hpp"
#include <cstring>

namespace host {
inline constexpr uint32_t liveReportAction = 303;
// The numbers are in the records: a new kind only at the end.
inline constexpr const wchar_t* liveReportKinds[]{L"WATCHDOG", L"ResourceTimeout", L"PoW32kWatchdog", L"USBXHCI", L"USBHUB3", L"NDIS"};
inline constexpr size_t liveReportsAtOnce = toldAtOnce, liveReportsMost = toldMost;

// A file of the folder that was not opened yet. `id` stands for its name, `written` is a FILETIME.
struct LiveReportFile { std::filesystem::path path; uint64_t id = 0, written = 0; uint32_t kind = 0; };
struct LiveReport { uint32_t kind = 0, code = 0; uint64_t written = 0; };
using LiveReportIds = ToldIds;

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
// What was told, so that neither a new start nor an update tells it again (told_once.hpp).
inline LiveReportIds liveReportsBefore(const std::vector<LiveReportFile>& files, uint64_t now) { return toldBefore(files, now); }
inline std::string liveReportBytes(const LiveReportIds& told) { return toldBytes(told); }
inline std::optional<LiveReportIds> parseLiveReportIds(const std::string& bytes) { return parseToldIds(bytes); }
inline std::optional<LiveReportIds> loadLiveReportIds(const std::filesystem::path& path) { return loadToldIds(path); }
inline void saveLiveReportIds(const std::filesystem::path& path, const LiveReportIds& told) { saveToldIds(path, told); }
template <class Sink> void emitLiveReport(const LiveReport& report, uint64_t now, uint64_t uptimeMs, Sink&& sink) noexcept {
  using Values = std::initializer_list<std::pair<const char*, int64_t>>;
  // (What is below zero is left out of the row.)
  const auto age = int64_t(now - report.written);
  try {
    sink(Values{{"action", liveReportAction}, {"stage", 1}, {"cause", report.kind}, {"win32", report.code}, {"reportUtc", int64_t(report.written / 10000000) - 11644473600ll},
      {"reportAgeSeconds", age < 0 ? -1 : age / 10000000}, {"started", age < 0 ? -1 : age / 10000 > int64_t(uptimeMs)}, {"ok", false}});
  } catch (...) {}
}
using LiveReportAccess = ToldOnceAccess<LiveReportFile, LiveReport>;
using LiveReportWatch = ToldOnceWatch<LiveReportFile, LiveReport>;
// The real folder, journal and file. (Windows writes its reports elsewhere only where an administrator set
// LiveKernelReportsPath in CrashControl\LiveKernelReports; the Host does not follow that.)
inline LiveReportAccess liveReportAccess() {
  const auto path = machineDirectory() / L"private" / L"live-reports.json";
  return {hostIsRegistered,
    [](const ToldStopping&) { wchar_t windows[MAX_PATH]{}; const UINT length = GetWindowsDirectoryW(windows, MAX_PATH); return length && length < MAX_PATH ? listLiveReports(std::filesystem::path(windows) / L"LiveKernelReports") : std::nullopt; },
    readLiveReport,
    [](const LiveReport& report) { return toldToJournal([&] { emitLiveReport(report, serviceRunUtcNow(), GetTickCount64(), [](auto values) { recordHostEvent("hostAction", values); }); }); },
    [path] { return loadLiveReportIds(path); }, [path](const LiveReportIds& told) { saveLiveReportIds(path, told); }};
}
// Looks when the start is long over, then every ten minutes.
class LiveReportReporter : public ToldOnceReporter<LiveReportFile, LiveReport> {
 public:
  explicit LiveReportReporter(LiveReportAccess access = liveReportAccess(), Wait first = std::chrono::minutes(2), Wait every = std::chrono::minutes(10)) : ToldOnceReporter(std::move(access), first, every) {}
};
}
