// live-report-v1 (live_report.hpp), on real files in a folder of this test's own: which files are reports and what their
// first bytes say, what a Host's first look tells and what later ones do, that each report is told once whatever fails in
// between, the record it becomes, the real journal writer, the way to the server, and the thread. Last this PC's own
// folder: that, and a real private file, only when this test is started as an administrator.
#include "host_diagnostics.hpp"
#include "live_report.hpp"
#include <iostream>
#include <map>
#include <stdexcept>

namespace {
using namespace host; using namespace std::chrono_literals;
int checks = 0;
void require(bool ok, const std::string& what) { ++checks; if (!ok) throw std::runtime_error(what); }
constexpr uint64_t second = 10000000ull, day = 86400 * second;

// The start of a small 64-bit kernel dump with this code. What follows the code is nothing the Host may read out.
std::string dump(uint32_t code, const std::string& signature = "PAGEDU64") {
  std::string bytes(4096, '\x5a'); bytes.replace(0, signature.size(), signature); std::memcpy(bytes.data() + 0x38, &code, sizeof(code)); return bytes;
}
struct Folder {
  std::filesystem::path path = std::filesystem::current_path() / L".artifacts" / (L"live-report-qa-" + temporarySuffix());
  Folder() { std::filesystem::create_directories(path); }
  ~Folder() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
  void put(const std::wstring& name, const std::string& bytes, uint64_t written) const {
    const auto file = path / name; std::filesystem::create_directories(file.parent_path());
    const WinHandle out(CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)); DWORD wrote = 0;
    const FILETIME at{DWORD(written), DWORD(written >> 32)};
    if (out.value == INVALID_HANDLE_VALUE || !WriteFile(out.value, bytes.data(), DWORD(bytes.size()), &wrote, nullptr) || wrote != bytes.size() || !SetFileTime(out.value, nullptr, nullptr, &at)) throw std::runtime_error("The test cannot write its own file");
  }
};
void names() {
  require(liveReportKind(L"WATCHDOG-20261227-0131.dmp") == 1 && liveReportKind(L"watchdog-20261227-0131-2.dmp") == 1 && liveReportKind(L"ResourceTimeout-20261227-0131.dmp") == 2 && liveReportKind(L"PoW32kWatchdog-20261227-0131.dmp") == 3 && liveReportKind(L"NDIS-20261227-0131.dmp") == 6, "A kind has another number than its records");
  require(!liveReportKind(L"Another-20261227-0131.dmp") && !liveReportKind(L"WATCHDOGS-20261227-0131.dmp") && !liveReportKind(L"WATCHDOG.dmp") && !liveReportKind(L""), "A name that is none of the kinds got one");
  require(liveReportId(L"WATCHDOG-20261227-0131.dmp") == liveReportId(L"watchdog-20261227-0131.DMP") && liveReportId(L"WATCHDOG-20261227-0131.dmp") != liveReportId(L"WATCHDOG-20261227-0131-1.dmp"), "One name is two reports, or two names one");
}
void files() {
  const Folder folder; const uint64_t now = serviceRunUtcNow();
  const auto none = listLiveReports(folder.path / L"LiveKernelReports"); require(none && none->empty(), "A PC without the folder is not one without reports");
  folder.put(L"WATCHDOG-20261227-0131.dmp", dump(0x141), now - 2 * second);
  folder.put(L"WATCHDOG\\WATCHDOG-20261226-0900.dmp", dump(0x141), now - day);
  folder.put(L"ResourceTimeout\\ResourceTimeout-20261227-0130.DMP", dump(0x1cc), now - 9 * second);
  folder.put(L"WATCHDOG\\notes.txt", "text", now); folder.put(L"WATCHDOG\\deeper\\WATCHDOG-20261227-0132.dmp", dump(0x141), now);
  const auto found = listLiveReports(folder.path);
  require(found && found->size() == 3 && (*found)[0].kind == 1 && (*found)[0].written == now - 2 * second && (*found)[1].kind == 2 && (*found)[2].kind == 1 && (*found)[2].written == now - day, "The reports are not the dumps of the folder and of its folders, newest first");
  folder.put(L"a-file", "text", now); require(!listLiveReports(folder.path / L"a-file"), "What cannot be read was called empty");
  for (size_t n = 0; n < liveReportsMost + 5; ++n) folder.put(L"many\\Another-" + std::to_wstring(n) + L".dmp", "", now - (n + 60) * second);
  const auto many = listLiveReports(folder.path); require(many && many->size() == liveReportsMost && many->front().kind == 1 && many->back().written > now - day, "Not the newest files were kept");
}
void header() {
  const Folder folder; const uint64_t written = serviceRunUtcNow() - 5 * second;
  const auto read = [&](const std::string& bytes) { folder.put(L"WATCHDOG-20261227-0131.dmp", bytes, written); return readLiveReport(listLiveReports(folder.path)->at(0)); };
  // The name says WATCHDOG; the code is what the header says.
  const auto lock = read(dump(0x1cc)); require(lock && lock->code == 0x1cc && lock->kind == 1 && lock->written == written, "The report is not what the dump's header says");
  require(!read(dump(0x141, "PAGEDUMP")) && !read(dump(0x141, "MDMP")) && !read("") && !read(dump(0x141).substr(0, 0x3b)) && !read(dump(0)), "A file that is no 64-bit kernel dump, or not yet one, was read as a report");
  // Windows still writes it.
  read(dump(0x141)); const auto file = listLiveReports(folder.path)->at(0);
  { const WinHandle writing(CreateFileW(file.path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    require(writing.value != INVALID_HANDLE_VALUE && readLiveReport(file).has_value(), "A report that is still being written cannot be read"); }
  { const WinHandle alone(CreateFileW(file.path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    require(alone.value != INVALID_HANDLE_VALUE && !readLiveReport(file), "A report nobody else may open was read"); }
  require(readLiveReport(file).has_value(), "... and is not read afterwards");
  std::filesystem::remove(file.path); require(!readLiveReport(file), "A report that is gone was read");
}
// One Host: a folder of real files, and a journal and a list in memory.
struct Host {
  Folder folder; bool registered = true, journal = true, disk = true; int listed = 0, opened = 0, saves = 0;
  std::vector<uint32_t> rows; std::optional<LiveReportIds> saved; std::optional<LiveReportWatch> watch;
  Host() { start(); }
  void start() {
    watch.emplace(LiveReportAccess{[this] { return registered; }, [this](const ToldStopping&) { ++listed; return listLiveReports(folder.path); }, [this](const LiveReportFile& file) { ++opened; return readLiveReport(file); },
      [this](const LiveReport& report) { rows.push_back(report.code); return journal; }, [this] { return saved; }, [this](const LiveReportIds& told) { if (!disk) throw std::runtime_error("disk"); saved = told; ++saves; }});
  }
  // The rows of one look.
  std::vector<uint32_t> look(int until = 1 << 30) { rows.clear(); try { watch->look([&] { return int(rows.size()) >= until; }); } catch (...) {} return rows; }
  void put(int n, uint32_t code, uint64_t age, const std::wstring& in = L"WATCHDOG\\") const { folder.put(in + L"WATCHDOG-" + std::to_wstring(n) + L".dmp", dump(code), serviceRunUtcNow() - age); }
};
using Rows = std::vector<uint32_t>;
void firstLook() {
  { Host none; require(none.look().empty() && none.opened == 0 && none.look().empty() && none.saves == 1, "A PC without reports had something to do at every look"); }
  // Fourteen of the last days and one of last month: the ten newest, newest first, and never the others.
  Host host; for (int n = 1; n <= 14; ++n) host.put(n, 0x100u + unsigned(n), unsigned(n) * day);
  host.put(40, 0x1cc, 40 * day);
  require(host.look() == Rows{0x101, 0x102, 0x103, 0x104, 0x105, 0x106, 0x107, 0x108, 0x109, 0x10a}, "The first look did not tell the ten newest");
  require(host.look().empty(), "A report was told twice"); host.start(); require(host.look().empty(), "A new start told them again");
  { Host old; old.put(1, 0x141, 29 * day); old.put(2, 0x141, 31 * day); require(old.look().size() == 1 && old.opened == 1, "Not the last 30 days were told"); }
  // A clock that ran ahead when Windows wrote it.
  { Host ahead; ahead.put(1, 0x141, 0 - 2 * day); require(ahead.look() == Rows{0x141}, "A report from ahead of the clock was left out"); }
}
void laterLooks() {
  Host host; host.put(1, 0x141, day); require(host.look() == Rows{0x141}, "The first report was not told");
  host.put(2, 0x1cc, 0); require(host.look() == Rows{0x1cc} && host.look().empty(), "A new report was not told once");
  // An old one that was not there before is new all the same: a clock that was wrong when Windows wrote it.
  host.put(3, 0x117, 400 * day); require(host.look() == Rows{0x117} && host.look().empty(), "A report with an old date was left out");
  // The whole dump of a report and its short one.
  host.put(4, 0x193, 0, L""); host.put(4, 0x193, second); require(host.look() == Rows{0x193} && host.look().empty(), "One report kept twice was told twice");
  host.start(); require(host.look().empty(), "A new start told them again");
  // Not a dump yet at the first look, then one.
  host.folder.put(L"WATCHDOG\\WATCHDOG-5.dmp", std::string(4096, '\0'), serviceRunUtcNow()); require(host.look().empty() && host.look().empty(), "Half a dump was told");
  host.put(5, 0x141, 0); require(host.look() == Rows{0x141} && host.look().empty(), "A dump that was finished later was not told once");
  // More than one look tells: the rest at the next one.
  for (int n = 20; n < 33; ++n) host.put(n, 0x141, unsigned(n) * second);
  require(host.look().size() == 10 && host.look().size() == 3 && host.look().empty(), "More than ten new reports were not told in two looks");
  // What is gone from the folder leaves the list as well.
  const auto kept = host.saved->size(); std::filesystem::remove_all(host.folder.path / L"WATCHDOG"); require(host.look().empty() && kept == 18 && host.saved->size() == 1, "The list grows for ever: " + std::to_string(host.saved->size()));
}
void failures() {
  // A Host that is not registered looks at nothing, and tells it all once it is.
  { Host host; host.registered = false; host.put(1, 0x141, day); require(host.look().empty() && host.listed == 0 && !host.saved, "A Host without a registration looked"); host.registered = true; require(host.look() == Rows{0x141}, "... and told nothing afterwards"); }
  // A row that never got to the disk was not told.
  { Host host; host.journal = false; host.put(1, 0x141, day); host.look(); host.journal = true; require(host.look() == Rows{0x141} && host.look().empty(), "A row the journal lost was not told again"); }
  // The list cannot be saved: nothing is told twice for as long as the service runs, and it is saved when that works again.
  { Host host; host.disk = false; host.put(1, 0x141, day); require(host.look() == Rows{0x141} && host.look().empty() && !host.saved, "A list that cannot be saved made the Host repeat itself"); host.disk = true; require(host.look().empty() && host.saved && host.saves == 1, "The list was not saved later"); host.start(); require(host.look().empty(), "A new start told it again"); }
  // The service stops in the middle: what was told is remembered, the rest comes after the next start, and nothing more than ten.
  { Host host; for (int n = 1; n <= 14; ++n) host.put(n, 0x100u + unsigned(n), unsigned(n) * day); require(host.look(3) == Rows{0x101, 0x102, 0x103}, "A stop did not end the look"); host.start(); require(host.look() == Rows{0x104, 0x105, 0x106, 0x107, 0x108, 0x109, 0x10a} && host.look().empty(), "A stop in the middle lost reports or repeated them"); }
  // The folder cannot be read now: nothing is decided and nothing forgotten.
  { bool readable = true; LiveReportIds kept; int told = 0; const std::vector<LiveReportFile> one{{L"a", 7, serviceRunUtcNow(), 1}};
    LiveReportWatch watch({[] { return true; }, [&](const ToldStopping&) { return readable ? std::optional(one) : std::nullopt; }, [](const LiveReportFile& file) { return std::optional(LiveReport{file.kind, 0x141, file.written}); }, [&](const LiveReport&) { ++told; return true; }, [] { return std::nullopt; }, [&](const LiveReportIds& ids) { kept = ids; }});
    const auto going = [] { return false; }; readable = false; watch.look(going); require(told == 0 && kept.empty(), "A folder that cannot be read was taken for an empty one"); readable = true; watch.look(going); readable = false; watch.look(going); readable = true; watch.look(going);
    require(told == 1 && kept == LiveReportIds{7}, "A folder that could not be read for a while made the Host repeat itself"); }
}
void record() {
  std::map<std::string, int64_t> row; std::string written; const auto sink = [&](auto values) { row.clear(); for (const auto& [key, value] : values) row[key] = value; written = hostLogEventFields(values); };
  // 2026-12-27 01:31:07 UTC, told ten minutes later on a PC that was started in between.
  const uint64_t made = (1798335067ull + 11644473600ull) * second;
  emitLiveReport({2, 0x1cc, made}, made + 600 * second, 599999, sink);
  require(written == "{\"action\":303,\"stage\":1,\"cause\":2,\"win32\":460,\"reportUtc\":1798335067,\"reportAgeSeconds\":600,\"started\":true,\"ok\":false}", "The Host's log keeps " + written);
  emitLiveReport({1, 0x141, made}, made + 600 * second, 600000, sink); require(row["started"] == 0 && row["cause"] == 1 && row["win32"] == 0x141, "Windows was called started since, or the report changed");
  // The clock was set back since: when Windows made it stands there, but neither how long ago nor what came after it.
  emitLiveReport({0, 0x15e, made}, made - 600 * second, 1000, sink); require(written == "{\"action\":303,\"stage\":1,\"cause\":0,\"win32\":350,\"reportUtc\":1798335067,\"ok\":false}", "A report from ahead of the clock is recorded as " + written);
}
void journal() {
  // The real way of a row, with this test's own disk behind the writer.
  std::vector<std::string> disk; bool works = true; operationalLogEnabled = true;
  hostLogWriter().start([&](const std::string& line) { std::this_thread::sleep_for(30ms); if (works) disk.push_back(line); return works; });
  const auto tell = liveReportAccess().tell; const LiveReport report{1, 0x141, serviceRunUtcNow() - 90 * second};
  const bool told = tell(report); const auto there = disk.size(); works = false; const bool lost = tell(report); works = true; const bool again = tell(report);
  hostLogWriter().stop(); operationalLogEnabled = false;
  require(told && there == 1 && disk[0].find("\"action\":303,\"stage\":1,\"cause\":1,\"win32\":321,") != std::string::npos && disk[0].find("\"reportAgeSeconds\":9") != std::string::npos, "The row was not on the disk when it was called told");
  require(!lost && again, "A row the disk refused was called told, or the next one was not");
}
void journey() {
  // Ten reports of a first look and a minute of ordinary rows after them: every one gets to the server, in reports that follow each other.
  Json history; auto& events = history.value.emplace<Json::Array>(); const auto now = serviceRunUtcNow();
  const auto add = [&](const std::string& fields) { events.push_back(JsonParser::parse("{\"time\":\"2026-12-27T02:00:00.000Z\",\"event\":\"hostAction\",\"values\":" + fields + "}")); };
  for (unsigned n = 0; n < 10; ++n) emitLiveReport({1, 0x141, now - (n + 1) * day}, now, 1000, [&](auto values) { add(hostLogEventFields(values)); });
  for (unsigned n = 0; n < 40; ++n) add("{\"action\":218,\"ok\":true,\"changed\":true,\"stage\":" + std::to_string(n) + "}");
  std::set<double> arrived; HostDiagnosticDelivery delivery; int reports = 0; bool more = true;
  for (; more && reports < 20; ++reports) {
    const auto sent = JsonParser::parse(buildHostDiagnosticReport(DisplayState{}, false, false, false, "", Json{}, history, true, 0, {}, {}, {}, &delivery));
    for (const auto& one : std::get<Json::Array>(sent.get("events").value)) if (one.get("values").get("action").number() == 303) { require(one.get("values").get("win32").number() == 0x141 && one.get("values").get("started").boolean() && one.get("values").get("reportAgeSeconds").number() >= 86400, "The report changed the record"); arrived.insert(one.get("values").get("reportUtc").number()); }
    more = delivery.acknowledged(true);
  }
  require(arrived.size() == 10 && reports < 20, "Only " + std::to_string(arrived.size()) + " of ten reports got to the server");
}
void list() {
  const LiveReportIds ids{1, 0xfedcba9876543210ull}; const std::string line = "{\"schema\":1,\"told\":[\"0000000000000001\",\"fedcba9876543210\"]}";
  require(liveReportBytes(ids) == line && parseLiveReportIds(line) == std::optional(ids) && liveReportBytes({}) == "{\"schema\":1,\"told\":[]}" && parseLiveReportIds(liveReportBytes({})) == std::optional(LiveReportIds{}), "The Host cannot read its own list");
  for (const std::string wrong : {std::string(), std::string("{}"), line + "\n", std::string("{\"schema\":2,\"told\":[]}"), std::string("{\"schema\":1,\"told\":[\"1\"]}"), std::string("{\"schema\":1,\"told\":[1]}"), std::string("{\"schema\":1,\"told\":[\"fedcba9876543210\",\"0000000000000001\"]}")}) require(!parseLiveReportIds(wrong), "Bytes that are not the Host's list were one: " + wrong);
  LiveReportIds most; for (uint64_t n = 0; n < liveReportsMost; ++n) most.insert(liveReportId(std::to_wstring(n)));
  require(most.size() == liveReportsMost && liveReportBytes(most).size() <= 16384 && parseLiveReportIds(liveReportBytes(most)) == std::optional(most), "The longest list cannot be read back");
  // A folder anyone can write to is not the Host's private folder: nothing in it is believed, nothing is written there.
  const Folder folder; const auto path = folder.path / L"live-reports.json"; const auto saves = [&](const LiveReportIds& told) { try { saveLiveReportIds(path, told); return true; } catch (...) { return false; } };
  require(!loadLiveReportIds(path), "A missing file was a list");
  folder.put(L"live-reports.json", line, serviceRunUtcNow()); require(!loadLiveReportIds(path) && !saves(most), "A file in a folder that is not private was taken for the Host's own");
  if (!elevated()) return;
  secureDirectory(folder.path, false); std::filesystem::remove(path);
  require(!loadLiveReportIds(path) && saves(most) && trustedPrivateFile(path) && loadLiveReportIds(path) == std::optional(most), "The list was not written as one private file and read back");
  require(saves(ids) && loadLiveReportIds(path) == std::optional(ids) && std::distance(std::filesystem::directory_iterator(folder.path), std::filesystem::directory_iterator()) == 1, "A new list did not replace the old one, or a temporary stayed");
}
void reporter() {
  const auto run = [](std::chrono::milliseconds first, std::chrono::milliseconds every, std::chrono::milliseconds live, bool fails) {
    std::vector<double> looks; const auto began = std::chrono::steady_clock::now(); const auto ms = [&] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count(); };
    { LiveReportAccess access; access.registered = [&]() -> bool { looks.push_back(ms()); if (fails) throw std::runtime_error("look"); return false; }; const LiveReportReporter one(std::move(access), first, every); std::this_thread::sleep_for(live); }
    return std::pair{looks, ms()};
  };
  { const auto [looks, ms] = run(100ms, 40ms, 600ms, false); require(looks.size() >= 3 && looks[0] >= 90 && looks[1] - looks[0] >= 30, "It did not wait for the first look and look again: " + std::to_string(looks.size())); }
  { const auto [looks, ms] = run(1ms, 40ms, 600ms, true); require(looks.size() >= 3, "A look that failed was the last one"); }
  { const auto [looks, ms] = run(10min, 10min, 50ms, false); require(looks.empty() && ms < 2000, "A service that stops waited for the first look: " + std::to_string(ms)); }
  { const auto [looks, ms] = run(1ms, 10min, 300ms, false); require(looks.size() == 1 && ms < 2000, "A service that stops waited for the next look: " + std::to_string(ms)); }
}
void real() {
  // Started as an administrator: the reports this PC's Windows has made. Nothing is told and nothing remembered.
  const bool administrator = elevated(); const auto found = liveReportAccess().files({}); std::string shown;
  if (administrator) require(found.has_value(), "An administrator cannot read this PC's reports: " + std::to_string(GetLastError()));
  if (found) for (const auto& file : *found) {
    const auto report = readLiveReport(file); const FILETIME at{DWORD(file.written), DWORD(file.written >> 32)}; SYSTEMTIME utc{}; FileTimeToSystemTime(&at, &utc); char text[80];
    sprintf_s(text, "%s\"%04u-%02u-%02uT%02u:%02uZ kind %u code 0x%X\"", shown.empty() ? "" : ",", utc.wYear, utc.wMonth, utc.wDay, utc.wHour, utc.wMinute, file.kind, report ? report->code : 0u); shown += text;
  }
  std::cout << "{\"case\":\"real\",\"administrator\":" << (administrator ? "true" : "false") << ",\"reports\":" << (found ? "[" + shown + "]" : "null") << "}\n";
}
}
int main() try {
  names(); files(); header(); firstLook(); laterLooks(); failures(); record(); journal(); journey(); list(); reporter(); real();
  std::cout << "{\"kind\":\"live-report\",\"passed\":12,\"checks\":" << checks << "}\n"; return 0;
} catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
