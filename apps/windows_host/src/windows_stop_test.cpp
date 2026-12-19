// windows-stop-v1 (windows_stop_record.hpp): which of Windows' own events belongs to the stop before this boot, the
// record it becomes, the wait for an event that comes late, and the real System log and graphics card of this PC.
#include "host_diagnostics.hpp"
#include "windows_stop_record.hpp"
#include <iostream>
#include <map>
#include <stdexcept>

namespace {
using namespace host; using namespace std::chrono_literals;
int checks = 0;
void require(bool ok, const std::string& what) { ++checks; if (!ok) throw std::runtime_error(what); }
constexpr uint64_t second = 10000000ull, boot = 134000000000000000ull;

void rule() {
  require(!windowsStopReason({}, boot), "No event is no reason");
  require(!windowsStopReason({{boot - 3600 * second, 0x50}}, boot), "An earlier boot's blue screen was taken for this stop");
  const auto silent = windowsStopReason({{boot + 9 * second, 0}, {boot - 86400 * second, 0x50}}, boot);
  require(silent && silent->cause == 2 && silent->bugcheck == 0, "A stop without a code was not read as silent");
  const auto blue = windowsStopReason({{boot + 9 * second, 0x139}}, boot);
  require(blue && blue->cause == 1 && blue->bugcheck == 0x139, "A blue screen's code was lost");
  require(windowsStopReason({{boot - 60 * second, 0}}, boot).has_value(), "A clock set during the boot hid the event");
  // Windows wrote down this start and no stop: the service had been ended and Windows shut down properly.
  require(windowsShutDownProperly({{boot + 2 * second, 0, true}, {boot - 86400 * second, 0x50}, {boot - 86403 * second, 0, true}}, boot), "A proper shutdown was called a stop");
  require(!windowsShutDownProperly({{boot + 5 * second, 0}, {boot + 2 * second, 0, true}}, boot), "A stop was called a proper shutdown");
  require(!windowsShutDownProperly({{boot - 86400 * second, 0}, {boot - 86403 * second, 0, true}}, boot) && !windowsShutDownProperly({}, boot), "Without this start in the log nothing is known");
  require(!windowsStopReason({{boot + 2 * second, 0, true}}, boot), "A start was read as a stop");
  require(graphicsDriverNumber(L"31.0.15.3941") == 153941 && graphicsDriverNumber(L"32.0.15.6094") == 156094 && !graphicsDriverNumber(L"") && !graphicsDriverNumber(L"1.6.5"), "31.0.15.3941 is not 153941");
  const auto card = graphicsCardOf(L"PCI\\VEN_10DE&DEV_1B38&SUBSYS_11E910DE&REV_A1\\4&23F93F77&0&00E0");
  require(card && card->vendor == 4318 && card->device == 0x1b38, "The card's PCI numbers are wrong");
  const auto ranked = [](const wchar_t* instance) { return graphicsRank(graphicsCardOf(instance)); };
  require(ranked(L"PCI\\VEN_10DE&DEV_1B38\\1") < ranked(L"PCI\\VEN_1002&DEV_73BF\\1") && ranked(L"PCI\\VEN_1002&DEV_73BF\\1") < ranked(L"PCI\\VEN_8086&DEV_4680\\1") && ranked(L"PCI\\VEN_8086&DEV_4680\\1") < graphicsRank(std::nullopt), "The processor's own graphics were named instead of the card");
  require(!graphicsCardOf(L"PCI\\VEN_1234&DEV_1111&SUBSYS_11001AF4&REV_02\\3&11583659&0&08") && !graphicsCardOf(L"ROOT\\DISPLAY\\0000"), "The display of a virtual machine was taken for a graphics card");
}
void record() {
  std::map<std::string, int64_t> row; const auto sink = [&](auto values) { row.clear(); for (const auto& [key, value] : values) row[key] = value; };
  emitWindowsStop({1, 0x50}, 900, GraphicsCard{4318, 7032, 153941}, sink);
  require(row["action"] == 286 && row["stage"] == 1 && row["cause"] == 1 && row["win32"] == 0x50 && row["runSeconds"] == 900 && row["graphicsVendor"] == 4318 && row["graphicsDevice"] == 7032 && row["graphicsDriver"] == 153941 && row["ok"] == 0, "The record is not what the server reads");
  emitWindowsStop({2, 0}, 1ull << 40, std::nullopt, sink);
  require(!row.count("graphicsVendor") && row["cause"] == 2 && row["runSeconds"] == 4294967295ll, "A PC without a graphics card names one");
  // Every field passes the Host's own list, as a number.
  const auto written = hostLogEventFields({{"action", 286}, {"graphicsVendor", 4318}, {"graphicsDevice", 7032}, {"graphicsDriver", 153941}, {"runSeconds", 900}});
  require(written == "{\"action\":286,\"graphicsVendor\":4318,\"graphicsDevice\":7032,\"graphicsDriver\":153941,\"runSeconds\":900}", "The Host's log keeps " + written);
}
void report() {
  // Both records of one stop, then a worker's crash and a day of ordinary events: the reason is still in the report.
  const auto row = [](const std::string& values, const char* time = "2026-12-19T01:00:00.000Z") { return JsonParser::parse("{\"time\":\"" + std::string(time) + "\",\"event\":\"hostAction\",\"values\":" + values + "}"); };
  DisplayState display; Json native, history; auto& events = history.value.emplace<Json::Array>();
  events.push_back(row("{\"action\":275,\"stage\":1,\"cause\":3,\"runSeconds\":900,\"ok\":false}"));
  events.push_back(row("{\"action\":286,\"stage\":1,\"cause\":1,\"win32\":80,\"runSeconds\":900,\"graphicsVendor\":4318,\"graphicsDevice\":6968,\"graphicsDriver\":153941,\"ok\":false}"));
  events.push_back(row("{\"action\":275,\"stage\":2,\"cause\":1,\"win32\":3221225477,\"runSeconds\":9,\"ok\":false}"));
  for (unsigned i = 0; i < 190; ++i) events.push_back(row("{\"action\":218,\"ok\":true,\"changed\":true,\"stage\":" + std::to_string(i % 7) + "}", "2026-12-19T02:00:00.000Z"));
  const auto sent = JsonParser::parse(buildHostDiagnosticReport(display, false, false, false, "", native, history));
  unsigned reasons = 0; for (const auto& one : std::get<Json::Array>(sent.get("events").value)) if (one.get("values").get("action").number() == 286) { ++reasons; require(one.get("values").get("win32").number() == 80 && one.get("values").get("graphicsDriver").number() == 153941, "The report changed the record"); }
  require(reasons == 1, "The reason of the stop was pushed out of the report");
}
void reporter() {
  const auto run = [](int readable, int present, int tries, std::chrono::milliseconds live) {
    int asked = 0; std::vector<WindowsStopReason> said; const auto began = std::chrono::steady_clock::now();
    { WindowsStopReporter one(boot, [&]() -> std::optional<std::vector<WindowsStopEvent>> { ++asked; if (asked <= readable) return std::nullopt; if (asked <= present) return std::vector<WindowsStopEvent>{}; return std::vector<WindowsStopEvent>{{boot + second, 0x50}}; },
        [&](const WindowsStopReason& reason) { said.push_back(reason); }, 20ms, tries); std::this_thread::sleep_for(live); }
    return std::tuple{asked, said, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count()};
  };
  { const auto [asked, said, ms] = run(2, 4, 36, 400ms); require(asked == 5 && said.size() == 1 && said[0].bugcheck == 0x50, "An event that came late was not read once: " + std::to_string(asked)); }
  { int said = 0; { WindowsStopReporter one(boot, [] { return std::optional(std::vector<WindowsStopEvent>{{boot + second, 0, true}}); }, [&](const WindowsStopReason&) { ++said; }, 20ms, 3); std::this_thread::sleep_for(200ms); } require(!said, "A proper shutdown left a record"); }
  { const auto [asked, said, ms] = run(0, 99, 3, 300ms); require(asked == 3 && said.size() == 1 && said[0].cause == 0, "A stop without an event left no record"); }
  { const auto [asked, said, ms] = run(0, 99, 9000, 50ms); require(said.size() == 1 && said[0].cause == 0 && ms < 400, "A service that stops waited for the event: " + std::to_string(ms)); }
}
void real() {
  const auto events = readWindowsStopEvents(); require(events.has_value(), "This PC's System log cannot be read: " + std::to_string(GetLastError()));
  for (size_t n = 1; n < events->size(); ++n) require((*events)[n - 1].utc >= (*events)[n].utc, "The events are not newest first");
  std::string shown; for (const auto& event : *events) { FILETIME at{DWORD(event.utc), DWORD(event.utc >> 32)}; SYSTEMTIME utc{}; FileTimeToSystemTime(&at, &utc); char text[64]; sprintf_s(text, "%04u-%02u-%02uT%02u:%02uZ %s 0x%X", utc.wYear, utc.wMonth, utc.wDay, utc.wHour, utc.wMinute, event.start ? "start" : "stop", event.bugcheck); shown += (shown.empty() ? "\"" : ",\"") + std::string(text) + '"'; }
  FILETIME now{}; GetSystemTimeAsFileTime(&now); const uint64_t here = ((uint64_t(now.dwHighDateTime) << 32) | now.dwLowDateTime) - GetTickCount64() * 10000;
  const auto reason = windowsStopReason(*events, here); require(reason.has_value() || windowsShutDownProperly(*events, here), "This PC's own start is not in its log");
  // What the service asks for: nothing older than the newest of this boot, and the same answer.
  const auto recent = readWindowsStopEvents(here); require(recent && !recent->empty() && recent->size() <= events->size() && windowsEventOfThisBoot(recent->back(), here) && (recent->size() == 1 || !windowsEventOfThisBoot((*recent)[recent->size() - 2], here)), "The search went past this boot");
  const auto same = windowsStopReason(*recent, here); require(same.has_value() == reason.has_value() && (!same || (same->cause == reason->cause && same->bugcheck == reason->bugcheck)) && windowsShutDownProperly(*recent, here) == windowsShutDownProperly(*events, here), "The short search says something else");
  const auto card = readGraphicsCard();
  std::cout << "{\"case\":\"real\",\"events\":[" << shown << "],\"thisBoot\":" << (reason ? int(reason->cause) : -1) << ",\"graphics\":" << (card ? "[" + std::to_string(card->vendor) + ',' + std::to_string(card->device) + ',' + std::to_string(card->driver) + ']' : "null") << "}\n";
}
}
int main() try {
  rule(); record(); report(); reporter(); real();
  std::cout << "{\"kind\":\"windows-stop\",\"passed\":5,\"checks\":" << checks << "}\n"; return 0;
} catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
