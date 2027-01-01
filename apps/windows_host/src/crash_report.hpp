#pragma once
// hostAction 314 (crash-place-v1): where a program of the Host crashed. hostAction 275 (process_exit_record.hpp) says that
// a process of the Host ended with a crash, not where. Windows writes that down for every crash (Application log,
// "Application Error" 1000). Stage 1, one record per crash:
//   format            the program: its place in crashedPrograms from 1
//   cause             the file it crashed in: its place in crashModules from 1, 0 another one
//   moduleOffset      how far into that file; absent when Windows did not know the file
//   moduleBuild       that file's own build, the last two parts of its version, 26100.10248 as 2610010248: a file of
//                     Windows or a driver is another one in every build. Absent for a file of the same program
//   missing           1: the file had been unloaded already
//   win32             the exception code: 0xC0000005 an access violation, 0xC0000409 the program ended itself
//   hostVersion       the version of the program that crashed, 1.1.123 as 1001123
//   runSeconds        how long it had run: the same as in the 275 record of that end
//   reportUtc         when Windows wrote it, UTC in seconds since 1970
//   reportAgeSeconds  how long before this record that was; absent when the clock was set back since
//   dropped           how many crashes at the same place, between the record before and this one, got none of their own
// What is not known is absent. No path, name, text, process number or computer is recorded. Stage 2 is crash_stack.hpp.
// Read by field: the message Windows shows is in its own language, the fields are not.
#include "crash_modules.hpp"
#include "told_once.hpp"
#include "windows_stop_record.hpp"
#include <array>
#include <map>

namespace host {
inline constexpr uint32_t crashPlaceAction = 314;
// The numbers are in the records: a new program only at the end.
inline constexpr const wchar_t* crashedPrograms[]{L"MultitapHost.exe", L"MultitapHostSettings.exe", L"MultitapHostTool.exe", L"MultitapDisplay.exe"};
using ProgramNames = std::vector<std::wstring>;

struct ProgramCrash {
  uint64_t id = 0, written = 0, started = 0;  // FILETIME; `started` 0: not known
  uint32_t program = 0, module = 0, code = 0;
  std::optional<uint32_t> offset, build, version;
  bool unloaded = false;
  // Among others (limitCrashPlaces): no row for this one, and how many such came before it.
  bool quiet = false; uint32_t left = 0;
};
// A number as Windows writes it there: hexadecimal, with or without 0x. nullopt: anything else.
inline std::optional<uint64_t> crashNumber(const std::wstring& text) {
  const size_t from = text.size() > 1 && text[0] == L'0' && (text[1] == L'x' || text[1] == L'X') ? 2 : 0; uint64_t value = 0;
  if (from == text.size() || text.size() - from > 16) return std::nullopt;
  for (size_t at = from; at < text.size(); ++at) {
    const wchar_t c = text[at]; const int digit = c >= L'0' && c <= L'9' ? c - L'0' : c >= L'a' && c <= L'f' ? c - L'a' + 10 : c >= L'A' && c <= L'F' ? c - L'A' + 10 : -1;
    if (digit < 0) return std::nullopt;
    value = value << 4 | uint64_t(digit);
  }
  return value;
}
// A field as text. Newer Windows keeps the process and the time it began as numbers, older ones everything as text.
inline std::wstring eventText(const EVT_VARIANT& value) {
  wchar_t number[24]{};
  switch (value.Type) {
    case EvtVarTypeString: return value.StringVal ? value.StringVal : L"";
    case EvtVarTypeUInt32: case EvtVarTypeHexInt32: swprintf_s(number, L"%x", value.UInt32Val); return number;
    case EvtVarTypeUInt64: case EvtVarTypeHexInt64: swprintf_s(number, L"%llx", static_cast<unsigned long long>(value.UInt64Val)); return number;
    default: return L"";
  }
}
struct FileVersionParts { unsigned a = 0, b = 0, c = 0, d = 0; };
inline std::optional<FileVersionParts> fileVersionParts(const std::wstring& text) {
  FileVersionParts v; int used = 0;
  if (swscanf_s(text.c_str(), L"%u.%u.%u.%u%n", &v.a, &v.b, &v.c, &v.d, &used) != 4 || size_t(used) != text.size() || (!v.a && !v.b && !v.c && !v.d)) return std::nullopt;
  return v;
}
// An event 1000 by its fields, in the order every Windows writes them: the program, its version and stamp, the file, its
// version and stamp, the exception code, the offset, the process, when that began, ... (`written`: when Windows wrote it,
// FILETIME.) nullopt: not one of `programs`, or not such an event.
inline std::optional<ProgramCrash> programCrashOf(uint64_t written, const std::vector<std::wstring>& fields, const ProgramNames& programs) {
  if (!written || fields.size() < 10) return std::nullopt;
  ProgramCrash crash; crash.written = written;
  for (size_t n = 0; n < programs.size() && !crash.program; ++n) if (!_wcsicmp(fields[0].c_str(), programs[n].c_str())) crash.program = uint32_t(n + 1);
  const auto code = crashNumber(fields[6]), offset = crashNumber(fields[7]), process = crashNumber(fields[8]), started = crashNumber(fields[9]);
  if (!crash.program || !code || !*code || *code > UINT32_MAX) return std::nullopt;
  crash.code = uint32_t(*code);
  if (started && *started <= written) crash.started = *started;
  if (const auto v = fileVersionParts(fields[1]); v && v->a < 1000 && v->b < 1000 && v->c < 1000) crash.version = v->a * 1000000 + v->b * 1000 + v->c;
  // A file that is gone again keeps its name with this behind it. Without a file the name is "unknown" and the offset an address.
  std::wstring file = fields[3]; constexpr std::wstring_view gone = L"_unloaded";
  if (file.size() > gone.size() && file.ends_with(gone)) { file.resize(file.size() - gone.size()); crash.unloaded = true; }
  const bool known = !file.empty() && _wcsicmp(file.c_str(), L"unknown");
  crash.module = known ? crashModule(file.c_str(), file.size()) : 0;
  if (known && offset && *offset <= UINT32_MAX) crash.offset = uint32_t(*offset);
  if (const auto v = fileVersionParts(fields[4]); known && v && _wcsicmp(file.c_str(), fields[0].c_str()) && v->d < 100000 && v->c * 100000ull + v->d <= UINT32_MAX) crash.build = v->c * 100000u + v->d;
  // What makes it this crash and no other (FNV-1a). The number of its row in the log begins again when somebody empties the log.
  crash.id = 14695981039346656037ull;
  for (const uint64_t part : {written, process.value_or(0), started.value_or(0), *code, offset.value_or(0)})
    for (int shift = 0; shift < 64; shift += 8) crash.id = (crash.id ^ (part >> shift & 255)) * 1099511628211ull;
  return crash;
}
// A program that crashes again and again in one place would fill the journal, and push everything else out of what the
// server gets: the first three of an hour (of the clock) are told, and the next one that is told says how many were not.
// By the clock, so that it stays the same whichever crash is the oldest in the log. `crashes`: newest first.
inline constexpr uint32_t crashesAtOnePlace = 3;
inline void limitCrashPlaces(std::vector<ProgramCrash>& crashes) {
  struct Place { uint64_t hour = 0; uint32_t told = 0, left = 0; }; std::map<std::array<uint64_t, 4>, Place> places;
  for (auto crash = crashes.rbegin(); crash != crashes.rend(); ++crash) {
    auto& place = places[{crash->program, crash->module, crash->code, crash->offset ? *crash->offset + 1ull : 0}];
    if (const uint64_t hour = crash->written / 36000000000ull; place.hour != hour) { place.hour = hour; place.told = 0; }
    crash->quiet = place.told >= crashesAtOnePlace; crash->left = 0;
    if (crash->quiet) ++place.left; else { ++place.told; crash->left = std::exchange(place.left, 0); }
  }
}
// The crashes of `programs` that stand in the log, newest first, at most `toldMost` of the last 30 days. Every account
// may read that log, and write to it: no more than `most` events are looked at, whatever they say. nullopt: it cannot be
// read now, not to its end, or the service stops.
inline constexpr size_t crashEventsMost = 2000;
inline std::optional<std::vector<ProgramCrash>> readProgramCrashes(const ProgramNames& programs, const ToldStopping& stopping = {}, size_t most = crashEventsMost) {
  std::wstring names; for (const auto& name : programs) names += (names.empty() ? L"Data='" : L" or Data='") + name + L"'";
  const auto query = L"*[System[Provider[@Name='Application Error'] and (EventID=1000) and TimeCreated[timediff(@SystemTime) <= " + std::to_wstring(toldDays * 86400000) + L"]] and EventData[" + names + L"]]";
  const EvtOwned found{EvtQuery(nullptr, L"Application", query.c_str(), EvtQueryChannelPath | EvtQueryReverseDirection)};
  const EvtOwned about{EvtCreateRenderContext(0, nullptr, EvtRenderContextSystem)}, fields{EvtCreateRenderContext(0, nullptr, EvtRenderContextUser)};
  if (!found.value || !about.value || !fields.value) return std::nullopt;
  std::vector<ProgramCrash> crashes;
  for (size_t looked = 0; looked < most && crashes.size() < toldMost; ++looked) {
    if (stopping && stopping()) return std::nullopt;
    EvtOwned event; DWORD returned = 0;
    if (!EvtNext(found.value, 1, &event.value, 1500, 0, &returned) || returned != 1) { if (GetLastError() != ERROR_NO_MORE_ITEMS) return std::nullopt; break; }
    const auto system = renderEventValues(about.value, event.value), data = renderEventValues(fields.value, event.value);
    if (!system || !data || system->size() <= EvtSystemTimeCreated || (*system)[EvtSystemTimeCreated].Type != EvtVarTypeFileTime) continue;
    std::vector<std::wstring> texts;
    for (const auto& value : *data) texts.push_back(eventText(value));
    if (const auto crash = programCrashOf((*system)[EvtSystemTimeCreated].FileTimeVal, texts, programs)) crashes.push_back(*crash);
  }
  limitCrashPlaces(crashes); return crashes;
}
template <class Sink> void emitProgramCrash(const ProgramCrash& crash, uint64_t now, Sink&& sink) noexcept {
  using Values = std::initializer_list<std::pair<const char*, int64_t>>;
  // (What is below zero is left out of the row.)
  const auto known = [](const std::optional<uint32_t>& value) { return value ? int64_t(*value) : -1; };
  try {
    sink(Values{{"action", crashPlaceAction}, {"stage", 1}, {"format", crash.program}, {"cause", crash.module}, {"moduleOffset", known(crash.offset)}, {"moduleBuild", known(crash.build)},
      {"missing", crash.unloaded ? 1 : -1}, {"win32", crash.code}, {"hostVersion", known(crash.version)}, {"runSeconds", crash.started ? int64_t((crash.written - crash.started) / 10000000) : -1},
      {"reportUtc", int64_t(crash.written / 10000000) - 11644473600ll}, {"reportAgeSeconds", int64_t(now - crash.written) / 10000000}, {"dropped", crash.left ? int64_t(crash.left) : -1}, {"ok", false}});
  } catch (...) {}
}
// The real log, journal and file.
using ProgramCrashAccess = ToldOnceAccess<ProgramCrash, ProgramCrash>;
inline ProgramCrashAccess programCrashAccess() {
  const auto path = machineDirectory() / L"private" / L"crash-reports.json";
  return {hostIsRegistered, [](const ToldStopping& stopping) { return readProgramCrashes(ProgramNames(std::begin(crashedPrograms), std::end(crashedPrograms)), stopping); }, [](const ProgramCrash& crash) { return std::optional(crash); },
    [](const ProgramCrash& crash) { return toldToJournal([&] { emitProgramCrash(crash, serviceRunUtcNow(), [](auto values) { recordHostEvent("hostAction", values); }); }); },
    [path] { return loadToldIds(path); }, [path](const ToldIds& told) { saveToldIds(path, told); }, [](const ProgramCrash& crash) { return crash.quiet; }};
}
// Set when a worker of the service ended with a crash. Never closed: whoever sees such an end may do so until the service is gone.
inline HANDLE programCrashAsked() { static const HANDLE asked = CreateEventW(nullptr, FALSE, FALSE, nullptr); return asked; }
inline void askForProgramCrashes() noexcept { if (const HANDLE asked = programCrashAsked()) SetEvent(asked); }
// Looks when the start is long over, and after each crash of a worker: Windows has written it down by the time the process
// is gone, or a little later. Otherwise four times a day, for the programs that are no workers of the service.
class ProgramCrashReporter : public ToldOnceReporter<ProgramCrash, ProgramCrash> {
 public:
  explicit ProgramCrashReporter(ProgramCrashAccess access = programCrashAccess(), Wait first = std::chrono::minutes(2), Wait every = std::chrono::hours(6))
      : ToldOnceReporter(std::move(access), first, every, programCrashAsked(), {std::chrono::seconds(3), std::chrono::seconds(12), std::chrono::seconds(45)}) {}
};
}
