// print-v1 on the host: the session.start grant, document titles, the printer
// security descriptor, the printer/port lifecycle and crash leftovers (with a
// substituted spooler), the session logic (window, acknowledgements, digest,
// cancel, backpressure, skipped jobs, revocation), the protected job files and
// the loopback listener with the real connection-owner lookup. No printer,
// port or spooler setting of this machine is created or changed.
#include <winsock2.h>
#include "print_redirection.hpp"
#include <winioctl.h>
#include <cstring>
#include <iostream>

namespace host {
// Deliver the same callbacks as PrintChannel before letting the controller
// run. No thread timing, socket, user lookup, printer or temporary job file.
struct PrintEndOrderTestAccess {
  struct Result { unsigned lookups = 0, ends = 0; bool transient = false, released = false; };
  static Result dispatch(const std::string& id, const std::vector<std::string>& frames, bool ownStop = false) {
    Result result;
    PrintRedirection printer;
    printer.sessionId_ = id;
    printer.options_.spooler = {};
    printer.options_.defaultPrinter = {};
    printer.options_.userSid = [&](DWORD) -> std::optional<std::wstring> { ++result.lookups; return std::nullopt; };
    printer.stopped_ = false;
    // The last reference to a queued, undelivered document must go before the hook.
    printer.arrivals_.emplace_back().owner = std::make_shared<int>(1);
    const std::weak_ptr<void> pending = printer.arrivals_.back().owner;
    printer.onEnded([&](bool transient) {
      ++result.ends;
      result.transient = transient;
      result.released = pending.expired();
    });
    for (const auto& frame : frames) printer.receive(frame);
    if (ownStop) printer.stop();
    printer.run();
    return result;
  }
  // The controller on its own thread; frames, documents and the next channel come from the test (print-hold-v1).
  static void begin(PrintRedirection& printer, const std::string& id, PrintRedirection::Options options) {
    printer.sessionId_ = id; printer.options_ = std::move(options); printer.stopped_ = false;
    printer.controller_ = std::thread([&printer] { printer.run(); });
  }
  static void receive(PrintRedirection& printer, const std::string& frame) { printer.receive(frame); }
  static void print(PrintRedirection& printer, PrintJob job) { { std::lock_guard lock(printer.mutex_); printer.arrivals_.push_back(std::move(job)); } printer.wake_.notify_all(); }
  static bool held(PrintRedirection& printer) { std::lock_guard lock(printer.mutex_); return printer.held_; }
  static bool attach(PrintRedirection& printer) { return printer.attach(); }
  static size_t carried(PrintRedirection& printer) { return printer.carried_; }
  // The bridge's side: what its thread does next, and an end the channel reports.
  static void next(SessionPrinter& bridge, std::function<void(PrintRedirection&)> step) { bridge.begin(std::move(step)); }
  static void end(PrintRedirection& printer, bool transient) { const auto hook = [&] { std::lock_guard lock(printer.mutex_); return printer.ended_; }(); if (hook) hook(transient); }
};
}  // namespace host

using namespace host;
namespace {
unsigned checks = 0;
void require(bool condition, const char* reason) { ++checks; if (!condition) throw std::runtime_error(reason); }
const std::string session = "00000000-0000-4000-8000-000000000240";
const std::wstring userSid = L"S-1-5-21-1111111111-2222222222-3333333333-1001";

std::vector<uint8_t> decode(const std::string& text) {
  DWORD length = 0;
  if (!CryptStringToBinaryA(text.data(), DWORD(text.size()), CRYPT_STRING_BASE64, nullptr, &length, nullptr, nullptr)) return {};
  std::vector<uint8_t> out(length);
  if (!CryptStringToBinaryA(text.data(), DWORD(text.size()), CRYPT_STRING_BASE64, out.data(), &length, nullptr, nullptr)) return {};
  out.resize(length); return out;
}
std::string sha256(const std::vector<uint8_t>& bytes) { PrintDigest digest; digest.update(bytes.data(), bytes.size()); return digest.finish(); }

void grant() {
  const auto start = [](const std::string& extra) { return JsonParser::parse("{\"type\":\"session.start\",\"mode\":\"stream\",\"sessionId\":\"" + session + "\"" + extra + '}'); };
  const auto url = "wss://vdi.example/api/v1/hosts/sessions/" + session + "/print";
  require(printSessionUrl(start(",\"printProtocol\":\"print-v1\",\"printUrl\":\"" + url + "\""), session) == url, "A granted start was not recognised");
  require(printSessionUrl(start(",\"printUrl\":\"" + url + "\""), session).empty(), "A URL without the grant started printing");
  require(printSessionUrl(start(",\"printProtocol\":\"print-v2\",\"printUrl\":\"" + url + "\""), session).empty(), "Another protocol started printing");
  require(printSessionUrl(start(",\"printProtocol\":\"print-v1\""), session).empty(), "A grant without a URL started printing");
  require(printSessionUrl(start(",\"printProtocol\":\"print-v1\",\"printUrl\":\"https://vdi.example/api/v1/hosts/sessions/" + session + "/print\""), session).empty(), "A non-WebSocket URL was accepted");
  require(printSessionUrl(start(",\"printProtocol\":\"print-v1\",\"printUrl\":\"wss://vdi.example/api/v1/hosts/sessions/other/print\""), session).empty(), "Another session's URL was accepted");
  require(printSessionUrl(JsonParser::parse("{\"type\":\"session.start\",\"mode\":\"rdp\",\"sessionId\":\"" + session + "\",\"printProtocol\":\"print-v1\",\"printUrl\":\"" + url + "\"}"), session).empty(), "An RDP start started streaming printing");
}

void titles() {
  require(printTitle(L"분기 보고서.docx - Word") == utf8(L"분기 보고서.docx - Word"), "A plain Korean title changed");
  require(printTitle(L"a\tb\r\nc\x7f") == "abc", "Control characters were kept");
  require(printTitle(std::wstring(500, L'x')).size() == printMaxTitleUnits, "A long title was not bounded");
  require(printTitle(L"ok\xd800") == "ok" && printTitle(L"\xdc00ok") == "ok", "A broken surrogate was kept");
  require(printTitle(L"\xd83d\xde00") == utf8(L"\xd83d\xde00"), "A surrogate pair was broken");
  const std::wstring edge = std::wstring(199, L'y') + L"\xd83d\xde00";
  require(wide(printTitle(edge)).size() == 199, "A pair cut at the bound was half kept");
  require(printTitle(L"").empty(), "An empty title is not empty");
}

void security() {
  const auto sddl = printerSecurityDescriptor(userSid);
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  require(ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr) != FALSE, "The printer descriptor is not valid SDDL");
  LocalFree(descriptor);
  require(sddl.find(L"(A;;SWRC;;;" + userSid + L")") != std::wstring::npos, "The session user cannot print");
  require(sddl.find(L";;;WD)") == std::wstring::npos && sddl.find(L";;;BU)") == std::wstring::npos && sddl.find(L";;;AU)") == std::wstring::npos && sddl.find(L";;;IU)") == std::wstring::npos, "Other users were granted access");
  require(sddl.find(L"(A;;LCSDRCWDWO;;;BA)") != std::wstring::npos && sddl.find(L"SW", sddl.find(L"(A;;LCSDRCWDWO;;;BA)")) > sddl.find(L";;;BA)", sddl.find(L"(A;;LCSDRCWDWO;;;BA)")), "Administrators were given Print");
  bool refused = false; try { (void)printerSecurityDescriptor(L"S-1-5-21-1)(A;;GA;;;WD"); } catch (...) { refused = true; }
  require(refused, "An injected SID was accepted");
  require(printOwnedPort(L"Multitap_Print_51000") && printOwnedPort(L"multitap_print_1"), "Our ports were not recognised");
  require(!printOwnedPort(L"Multitap_Print_") && !printOwnedPort(L"Multitap_PrintX") && !printOwnedPort(L"Multitap_Print_12a") && !printOwnedPort(L"Multitap_Print_123456") && !printOwnedPort(L"Multitap_Print_0") && !printOwnedPort(L"Multitap_Print_65536") && !printOwnedPort(L"Multitap_Print_00001") && !printOwnedPort(L"IP_192.0.2.5") && !printOwnedPort(L"LPT1:"), "A foreign port looked like ours");
}

// A fake spooler: printers (name, port) and ports, with every call logged.
struct FakeSpooler {
  bool running = true, driver = true, monitor = true; DWORD addPrinterError = 0, addPortError = 0, deletePrinterError = 0, quarantineError = 0;
  int deletes = 0, quarantines = 0, waits = 0;
  std::vector<PrintPrinterEntry> printers; std::vector<std::wstring> ports; std::vector<std::wstring> log; std::wstring sddl;
  std::function<void()> removal;  // what the removal of a printer waits for first
  PrintSpoolerAccess access() {
    PrintSpoolerAccess value;
    value.spoolerRunning = [this] { return running; }; value.driverAvailable = [this] { return driver; }; value.monitorAvailable = [this] { return monitor; };
    value.printers = [this] { return printers; }; value.ports = [this] { return ports; };
    value.addPort = [this](const std::wstring& port, uint16_t tcp) { log.push_back(L"addPort:" + port + L":" + std::to_wstring(tcp)); if (addPortError) return addPortError; ports.push_back(port); return DWORD(0); };
    value.deletePort = [this](const std::wstring& port) { log.push_back(L"deletePort:" + port); std::erase_if(ports, [&](const auto& item) { return samePrintText(item, port); }); return DWORD(0); };
    value.addPrinter = [this](const std::wstring& name, const std::wstring& port, const std::wstring& security) { log.push_back(L"addPrinter:" + name + L":" + port); if (addPrinterError) return addPrinterError; sddl = security; printers.push_back({name, port, printDriverName}); return DWORD(0); };
    value.deletePrinter = [this](const std::wstring& name) { if (removal) removal(); ++deletes; log.push_back(L"deletePrinter:" + name); if (deletePrinterError) return deletePrinterError; std::erase_if(printers, [&](const auto& item) { return samePrintText(item.name, name); }); return DWORD(0); };
    value.quarantinePrinter = [this](const std::wstring& name) { ++quarantines; log.push_back(L"quarantine:" + name); if (quarantineError) return quarantineError; for (auto& printer : printers) if (samePrintText(printer.name, name)) printer.port = L"nul:"; return DWORD(0); };
    value.retryWait = [this] { ++waits; };
    value.printingTitle = [](const std::wstring&) { return std::wstring(L"Document"); };
    return value;
  }
  bool hasPrinter(const std::wstring& name) const { return std::any_of(printers.begin(), printers.end(), [&](const auto& item) { return item.name == name; }); }
  bool hasPort(const std::wstring& name) const { return std::find(ports.begin(), ports.end(), name) != ports.end(); }
};

void lifecycle() {
  FakeSpooler spooler;
  spooler.printers = {{L"Office", L"IP_192.0.2.5", L"Other"}, {printLegacyQueueName, L"Multitap_Print_50000", printDriverName}, {L"Renamed by someone", L"Multitap_Print_50001", printDriverName}};
  spooler.ports = {L"LPT1:", L"IP_192.0.2.5", L"Multitap_Print_50000", L"Multitap_Print_50001", L"Multitap_Print_50002", L"Multitap_PrintX"};
  PrintQueueKeeper keeper(spooler.access());
  require(keeper.install(userSid, 51000) == PrintSetup::ready && keeper.installed(), "The printer was not installed");
  require(spooler.hasPrinter(L"Office") && spooler.hasPort(L"IP_192.0.2.5") && spooler.hasPort(L"LPT1:") && spooler.hasPort(L"Multitap_PrintX"), "A foreign printer or port was touched");
  require(!spooler.hasPrinter(L"Renamed by someone") && !spooler.hasPort(L"Multitap_Print_50000") && !spooler.hasPort(L"Multitap_Print_50001") && !spooler.hasPort(L"Multitap_Print_50002"), "Leftovers of an earlier run stayed");
  require(spooler.hasPrinter(printQueueName) && spooler.hasPort(L"Multitap_Print_51000") && spooler.printers.back().port == L"Multitap_Print_51000", "The session printer is not on its own port");
  require(spooler.sddl == printerSecurityDescriptor(userSid), "The printer was created without the session user's descriptor");
  keeper.remove();
  require(!spooler.hasPrinter(printQueueName) && !spooler.hasPort(L"Multitap_Print_51000") && spooler.hasPrinter(L"Office") && !keeper.installed(), "Removal left the printer or touched another");
  keeper.remove();  // idempotent
  require(spooler.log.back() == L"deletePort:Multitap_Print_51000", "A second removal called the spooler again");

  // A queue that cannot be deleted never stays on the port whose listener
  // closes. Tried three times, then paused, emptied and moved to "nul:"; the port goes; the next
  // session's leftovers sweep deletes the quarantined queue and installs as usual.
  {
    FakeSpooler stuck; PrintQueueKeeper stuckKeeper(stuck.access());
    require(stuckKeeper.install(userSid, 51002) == PrintSetup::ready, "The printer was not installed");
    stuck.deletePrinterError = ERROR_ACCESS_DENIED; stuck.deletes = 0;
    stuckKeeper.remove();
    require(stuck.deletes == 3 && stuck.waits == 2 && stuck.quarantines == 1, "A queue that could not be deleted was not retried and then quarantined");
    require(stuck.hasPrinter(printQueueName) && stuck.printers.back().port == L"nul:" && !stuck.hasPort(L"Multitap_Print_51002") && !stuckKeeper.installed(), "A queue stayed on the closed listener's port");
    stuck.deletePrinterError = 0;
    PrintQueueKeeper next(stuck.access());
    require(next.install(userSid, 51004) == PrintSetup::ready && stuck.printers.size() == 1 && stuck.printers.back().port == L"Multitap_Print_51004", "The quarantined queue was not removed by the next session");
    // A quarantine that fails as well: the port is not deleted under a queue that still uses it.
    FakeSpooler stubborn; PrintQueueKeeper own(stubborn.access()); require(own.install(userSid, 51005) == PrintSetup::ready, "install");
    stubborn.deletePrinterError = ERROR_ACCESS_DENIED; stubborn.quarantineError = ERROR_ACCESS_DENIED;
    own.remove();
    require(stubborn.hasPrinter(printQueueName) && stubborn.hasPort(L"Multitap_Print_51005") && stubborn.quarantines == 1 && !own.installed(), "A failed quarantine deleted a port still in use");
    // A queue on "nul:" is ours only with our name and driver.
    FakeSpooler other; other.printers = {{printQueueName, L"nul:", L"Other driver"}, {L"Someone's", L"nul:", printDriverName}}; other.ports = {};
    require(PrintQueueKeeper(other.access()).removeLeftovers() == 0 && other.printers.size() == 2, "A queue on nul: that is not ours was deleted");
  }
  // Someone else's printer of the same name stays untouched; no install.
  FakeSpooler conflict; conflict.printers = {{printQueueName, L"LPT1:", L"Other"}}; conflict.ports = {L"LPT1:"};
  PrintQueueKeeper second(conflict.access());
  require(second.install(userSid, 51001) == PrintSetup::nameConflict && conflict.printers.size() == 1 && conflict.ports.size() == 1 && !second.installed(), "A foreign printer of the same name was replaced");
  FakeSpooler samePrefix; samePrefix.printers = {{printQueueName, L"Multitap_Print_50003", L"Other driver"}}; samePrefix.ports = {L"Multitap_Print_50003"};
  require(PrintQueueKeeper(samePrefix.access()).install(userSid, 51001) == PrintSetup::nameConflict && samePrefix.printers.size() == 1 && samePrefix.ports.size() == 1 && samePrefix.log.empty(), "A foreign same-name queue with only our port prefix was removed");
  FakeSpooler pending; pending.printers = {{printLegacyQueueName, L"Multitap_Print_50001", printDriverName}}; pending.ports = {L"Multitap_Print_50001"};
  unsigned recovery = 0;
  require(PrintQueueKeeper(pending.access()).install(userSid, 51001, [&] { ++recovery; return false; }) == PrintSetup::failed && recovery == 1 && pending.printers.size() == 1 && pending.ports.size() == 1 && pending.log.empty(), "A failed default recovery still removed the legacy queue");
  for (const uint32_t result : {27u, 28u, 30u, 32u, UINT32_MAX}) {
    FakeSpooler unknown; unknown.printers = {{printLegacyQueueName, L"Multitap_Print_50001", printDriverName}}; unknown.ports = {L"Multitap_Print_50001"};
    require(PrintQueueKeeper(unknown.access()).install(userSid, 51001, [&] { return acceptPrintRecovery(result); }) == PrintSetup::failed && unknown.printers.size() == 1 && unknown.ports.size() == 1 && unknown.log.empty(), "An unknown or wrong-operation recovery result authorized legacy cleanup");
  }
  for (const uint32_t result : {0u, 29u, 31u}) {
    FakeSpooler recovered; recovered.printers = {{printLegacyQueueName, L"Multitap_Print_50001", printDriverName}}; recovered.ports = {L"Multitap_Print_50001"};
    PrintQueueKeeper ready(recovered.access());
    require(ready.install(userSid, 51001, [&] { return acceptPrintRecovery(result); }) == PrintSetup::ready && recovered.hasPrinter(printQueueName) && !recovered.hasPrinter(printLegacyQueueName), "A known recovery result did not permit normal queue migration");
    ready.remove();
  }
  FakeSpooler changed; PrintQueueKeeper owned(changed.access()); require(owned.install(userSid, 51001) == PrintSetup::ready, "Changed queue setup");
  changed.printers.front().driver = L"Other driver"; changed.log.clear(); owned.remove();
  require(changed.printers.size() == 1 && changed.ports.size() == 1 && changed.log.empty(), "Session cleanup removed a replaced foreign queue or its live port");
  // A refused printer leaves no port behind.
  FakeSpooler refused; refused.addPrinterError = ERROR_ACCESS_DENIED;
  PrintQueueKeeper third(refused.access());
  require(third.install(userSid, 51002) == PrintSetup::failed && refused.ports.empty() && refused.printers.empty(), "A failed printer left its port");
  FakeSpooler noPort; noPort.addPortError = ERROR_ACCESS_DENIED;
  PrintQueueKeeper fourth(noPort.access());
  require(fourth.install(userSid, 51003) == PrintSetup::failed && noPort.printers.empty(), "A printer was added without its port");
  // Nothing is installed when Windows lacks the in-box parts or the spooler.
  FakeSpooler bare; bare.driver = false;
  require(PrintQueueKeeper(bare.access()).install(userSid, 51004) == PrintSetup::driverUnavailable && bare.log.empty(), "A missing driver did not refuse");
  FakeSpooler stopped; stopped.running = false;
  require(PrintQueueKeeper(stopped.access()).install(userSid, 51005) == PrintSetup::spoolerUnavailable && stopped.log.empty(), "A stopped spooler did not refuse");
  require(PrintQueueKeeper(FakeSpooler{}.access()).install(L"not-a-sid", 51006) == PrintSetup::failed, "An invalid user was accepted");
}

PrintJob memoryJob(const std::string& id, std::vector<uint8_t> bytes, const std::string& title = utf8(L"보고서")) {
  auto data = std::make_shared<std::vector<uint8_t>>(std::move(bytes));
  PrintJob job; job.id = id; job.size = data->size(); job.sha256 = sha256(*data); job.title = title;
  job.read = [data](uint64_t offset, uint8_t* out, size_t size) { if (offset > data->size() || size > data->size() - offset) return false; std::memcpy(out, data->data() + offset, size); return true; };
  job.owner = data;
  return job;
}
std::string ready(const std::string& id, int chunk, int window, uint64_t maximum) {
  return "{\"type\":\"print.ready\",\"sessionId\":\"" + id + "\",\"protocol\":\"print-v1\",\"limits\":{\"chunkBytes\":" + std::to_string(chunk) + ",\"windowChunks\":" + std::to_string(window) + ",\"maxJobBytes\":" + std::to_string(maximum) + "}}";
}
constexpr const char* printClosed = R"({"type":"print.channel.closed"})";
constexpr const char* printRevoked = R"({"type":"print.error","reason":"print_policy_changed"})";
constexpr const char* printAway = R"({"type":"print.error","reason":"print_stream_away"})";
void expectPrintEnd(const std::vector<std::string>& frames, bool transient) {
  const auto result = PrintEndOrderTestAccess::dispatch(session, frames);
  require(result.lookups == 0, "A queued ready ran after the channel ended");
  require(result.ends == 1 && result.released, "The end was missing, duplicated or reported before releasing the job");
  require(result.transient == transient, transient ? "A transport end became final" : "A final print error was retried");
}
void endRevoked() {
  expectPrintEnd({ready(session, 1024, 2, 4096), printRevoked, printClosed}, false);
  expectPrintEnd({printRevoked}, false);
  expectPrintEnd({R"({"type":"print.error"})", printClosed}, false);
}
void endSticky() {
  expectPrintEnd({printRevoked, printAway, printClosed}, false);
  expectPrintEnd({printAway, printRevoked, printClosed}, false);
  std::vector<std::string> full(256, R"({"type":"print.ack","jobId":"test","offset":1})");
  full.push_back(printRevoked);
  full.push_back(printClosed);
  expectPrintEnd(full, false);
  std::vector<std::string> overflow(257, R"({"type":"print.ack","jobId":"test","offset":1})");
  overflow.push_back(printClosed);
  expectPrintEnd(overflow, false);
}
void endTransient() {
  expectPrintEnd({ready(session, 1024, 2, 4096), printClosed}, true);
  expectPrintEnd({printAway, printClosed}, true);
  expectPrintEnd({R"({"type":"print.error","reason":"print_pair_timeout"})", printClosed}, true);
  expectPrintEnd({printAway}, true);
}
void endLocal() {
  expectPrintEnd({R"({"type":"print.ack","jobId":"test","offset":1})"}, false);
  const auto own = PrintEndOrderTestAccess::dispatch(session, {printAway, printClosed}, true);
  require(own.ends == 0 && own.lookups == 0, "A local stop reported a fresh end");
}
struct Wire {
  std::vector<Json> sent; bool full = false;
  PrintSessionCore::Send send() { return [this](const std::string& message) { if (full) return false; sent.push_back(JsonParser::parse(message)); return true; }; }
  std::vector<Json> take() { auto out = std::move(sent); sent.clear(); return out; }
};

void sessionCore() {
  Wire wire; int installs = 0, removes = 0;
  PrintSessionCore core(session, wire.send(), {[&] { ++installs; return PrintSetup::ready; }, [&] { ++removes; }});
  require(!core.message(JsonParser::parse("{\"type\":\"print.ack\",\"jobId\":\"x\",\"offset\":1}")), "A message before ready was accepted");
  require(core.message(JsonParser::parse(ready(session, 1024, 2, 1 << 20))) && installs == 1, "Ready did not install the printer");
  auto sent = wire.take();
  require(sent.size() == 1 && sent[0].get("type").string() == "print.queue" && sent[0].get("state").string() == "ready", "The client was not told the printer is ready");
  require(!core.message(JsonParser::parse(ready(session, 1024, 2, 1 << 20))), "A second ready was accepted");

  // One document: header, two chunks (window), more after each acknowledgement, end.
  std::vector<uint8_t> pdf(3000); for (size_t i = 0; i < pdf.size(); ++i) pdf[i] = uint8_t(i * 7 + 3);
  core.offer(memoryJob("job1", pdf)); core.pump();
  sent = wire.take();
  require(sent.size() == 3 && sent[0].get("type").string() == "print.job" && sent[0].get("jobId").string() == "job1" && sent[0].get("size").number() == 3000 &&
          sent[0].get("format").string() == "pdf" && sent[0].get("title").string() == utf8(L"보고서"), "The header is wrong");
  require(sent[1].get("type").string() == "print.chunk" && sent[1].get("offset").number() == 0 && sent[2].get("offset").number() == 1024, "Chunks are out of order");
  core.pump(); require(wire.take().empty(), "More than the window was sent without acknowledgements");
  std::vector<uint8_t> received;
  for (const auto& chunk : {sent[1], sent[2]}) { const auto bytes = decode(chunk.get("data").string()); received.insert(received.end(), bytes.begin(), bytes.end()); }
  // A future or another job's acknowledgement opens no room.
  core.message(JsonParser::parse("{\"type\":\"print.ack\",\"jobId\":\"job1\",\"offset\":9999}")); core.message(JsonParser::parse("{\"type\":\"print.ack\",\"jobId\":\"other\",\"offset\":2048}"));
  core.pump(); require(wire.take().empty(), "An invalid acknowledgement opened the window");
  require(core.message(JsonParser::parse("{\"type\":\"print.ack\",\"jobId\":\"job1\",\"offset\":1024}")), "An acknowledgement was refused");
  // The last chunk fits the window again; the end (all bytes sent) follows at once.
  core.pump(); sent = wire.take();
  require(sent.size() == 2 && sent[0].get("offset").number() == 2048 && decode(sent[0].get("data").string()).size() == 952, "The last chunk did not follow the acknowledgement");
  { const auto last = decode(sent[0].get("data").string()); received.insert(received.end(), last.begin(), last.end()); }
  require(sent[1].get("type").string() == "print.end" && sent[1].get("jobId").string() == "job1" && sent[1].get("sha256").string() == sha256(pdf) && received == pdf, "The document did not arrive intact");
  core.message(JsonParser::parse("{\"type\":\"print.ack\",\"jobId\":\"job1\",\"offset\":3000}"));
  core.pump(); require(wire.take().empty(), "A late acknowledgement of an ended job sent something");
  require(core.message(JsonParser::parse("{\"type\":\"print.result\",\"jobId\":\"job1\",\"result\":\"printed\"}")), "A result was refused");

  // A client cancel ends only that job; the next one starts at once.
  core.offer(memoryJob("job2", std::vector<uint8_t>(5000, 1))); core.offer(memoryJob("job3", std::vector<uint8_t>(10, 2)));
  core.pump(); sent = wire.take();
  require(sent.size() == 3 && sent[0].get("jobId").string() == "job2", "The second job did not start");
  core.message(JsonParser::parse("{\"type\":\"print.cancel\",\"jobId\":\"job2\"}"));
  core.pump(); sent = wire.take();
  require(sent.size() == 3 && sent[0].get("type").string() == "print.job" && sent[0].get("jobId").string() == "job3" && sent[2].get("type").string() == "print.end", "The job after a cancel did not go");

  // Backpressure: nothing is lost, the job continues when the channel drains.
  wire.full = true; core.offer(memoryJob("job4", std::vector<uint8_t>(100, 4))); core.pump();
  require(wire.sent.empty() && core.busy(), "A full channel lost the job");
  wire.full = false; core.pump(); sent = wire.take();
  require(sent.size() == 3 && sent[0].get("jobId").string() == "job4" && sent[2].get("type").string() == "print.end", "The job did not resume after backpressure");

  // The relay's error (revocation, session end) removes the printer at once.
  core.offer(memoryJob("job5", std::vector<uint8_t>(4000, 5))); core.pump(); wire.take();
  require(!core.message(JsonParser::parse("{\"type\":\"print.error\",\"reason\":\"print_policy_changed\"}")), "An error did not close the channel");
  core.closed();
  require(removes == 1 && !core.installed() && !core.busy(), "The printer stayed after the channel closed");
  core.offer(memoryJob("job6", std::vector<uint8_t>(10, 6))); core.pump();
  require(wire.sent.empty(), "A document was offered after the channel closed");
  core.closed(); require(removes == 1, "Removal ran twice");
}

// channel-resume-v1: when a pair ends, the documents the client never heard of are counted (the next pair says
// so once); the ones it heard of it counts itself.
void sessionUnsent() {
  Wire wire;
  PrintSessionCore core(session, wire.send(), {[] { return PrintSetup::ready; }, [] {}});
  require(core.unsent() == 0, "An idle printer has unsent documents");
  require(core.message(JsonParser::parse(ready(session, 1024, 2, 1 << 20))), "Ready was refused");
  wire.take();
  // Three documents arrive while the channel is full: none was announced.
  wire.full = true;
  // Larger than the window (two chunks of 1024), so the first document stays in transfer.
  for (const char* id : {"a", "b", "c"}) core.offer(memoryJob(id, std::vector<uint8_t>(5000, 1)));
  core.pump();
  require(core.unsent() == 3, "Documents that were never announced were not counted");
  // The first is announced (the client counts it from here on); two still wait.
  wire.full = false; core.pump();
  const auto sent = wire.take();
  require(!sent.empty() && sent[0].get("type").string() == "print.job" && sent[0].get("jobId").string() == "a", "The first document was not announced");
  require(core.unsent() == 2, "An announced document was counted twice");
  // The new pair's printer says it once, with the fixed reason the client already shows.
  core.skipped("print_job_failed"); core.pump();
  bool said = false; for (const auto& value : wire.take()) if (value.get("type").string() == "print.skipped" && value.get("reason").string() == "print_job_failed") said = true;
  require(said, "The lost documents were not reported");
  core.closed();
  require(core.unsent() == 0, "A closed printer still counts documents");
}

void sessionLimits() {
  Wire wire; int removes = 0;
  PrintSessionCore core(session, wire.send(), {[] { return PrintSetup::ready; }, [&] { ++removes; }});
  require(!core.message(JsonParser::parse(ready("another-session", 1024, 2, 1 << 20))), "Another session's ready was accepted");
  require(!core.message(JsonParser::parse(ready(session, 512, 2, 1 << 20))), "A chunk below the minimum was accepted");
  require(!core.message(JsonParser::parse(ready(session, 262144, 2, 1 << 20))), "A chunk above the maximum was accepted");
  require(core.message(JsonParser::parse(ready(session, 1024, 4, 2000))), "Valid limits were refused");
  wire.take();
  core.offer(memoryJob("big", std::vector<uint8_t>(2001, 9))); core.pump();
  auto sent = wire.take();
  require(sent.size() == 1 && sent[0].get("type").string() == "print.skipped" && sent[0].get("reason").string() == "print_job_too_large", "A document above the relay's limit was offered");
  core.skipped("print_storage_unavailable"); core.pump(); sent = wire.take();
  require(sent.size() == 1 && sent[0].get("reason").string() == "print_storage_unavailable", "A skipped notice was lost");
  // A read failure cancels only that document.
  PrintJob broken = memoryJob("broken", std::vector<uint8_t>(100, 1)); broken.read = [](uint64_t, uint8_t*, size_t) { return false; };
  core.offer(std::move(broken)); core.offer(memoryJob("after", std::vector<uint8_t>(10, 3))); core.pump(); sent = wire.take();
  require(sent.size() == 5 && sent[0].get("jobId").string() == "broken" && sent[1].get("type").string() == "print.cancel" && sent[2].get("jobId").string() == "after" && sent[4].get("type").string() == "print.end", "A read failure was not limited to its document");

  // The printer could not be prepared: the client is told why; nothing is offered.
  Wire other; int otherRemoves = 0;
  PrintSessionCore failed(session, other.send(), {[] { return PrintSetup::nameConflict; }, [&] { ++otherRemoves; }});
  require(failed.message(JsonParser::parse(ready(session, 1024, 2, 1 << 20))), "A failed setup closed the channel");
  sent = other.take();
  require(sent.size() == 1 && sent[0].get("state").string() == "unavailable" && sent[0].get("reason").string() == "print_name_conflict", "The setup failure was not reported");
  failed.offer(memoryJob("x", std::vector<uint8_t>(10, 1))); failed.pump(); failed.closed();
  require(other.sent.empty() && otherRemoves == 0, "A queue that was never installed offered a document or was removed");
}

std::filesystem::path scratch(const wchar_t* name) {
  const auto root = std::filesystem::temp_directory_path() / (std::wstring(name) + L"-" + std::to_wstring(GetCurrentProcessId()));
  std::error_code ignored; std::filesystem::remove_all(root, ignored); std::filesystem::create_directories(root);
  return root;
}
bool junction(const std::filesystem::path& link, const std::filesystem::path& target) {
  if (!CreateDirectoryW(link.c_str(), nullptr)) return false;
  const HANDLE directory = CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (directory == INVALID_HANDLE_VALUE) return false;
  const std::wstring substitute = L"\\??\\" + target.wstring(), print = target.wstring();
  const size_t names = (substitute.size() + 1 + print.size() + 1) * sizeof(wchar_t);
  std::vector<unsigned char> buffer(16 + names, 0);
  const auto put16 = [&](size_t at, size_t value) { buffer[at] = BYTE(value & 0xff); buffer[at + 1] = BYTE((value >> 8) & 0xff); };
  const DWORD tag = IO_REPARSE_TAG_MOUNT_POINT;
  std::memcpy(buffer.data(), &tag, 4);
  put16(4, 8 + names); put16(8, 0); put16(10, substitute.size() * 2); put16(12, (substitute.size() + 1) * 2); put16(14, print.size() * 2);
  std::memcpy(buffer.data() + 16, substitute.c_str(), (substitute.size() + 1) * 2);
  std::memcpy(buffer.data() + 16 + (substitute.size() + 1) * 2, print.c_str(), (print.size() + 1) * 2);
  DWORD returned = 0;
  const bool made = DeviceIoControl(directory, FSCTL_SET_REPARSE_POINT, buffer.data(), DWORD(buffer.size()), nullptr, 0, &returned, nullptr) != FALSE;
  CloseHandle(directory); return made;
}
size_t jobFiles(const std::filesystem::path& folder) {
  size_t count = 0;
  for (const auto& entry : std::filesystem::directory_iterator(folder)) if (entry.path().filename().wstring().rfind(L"job-", 0) == 0) ++count;
  return count;
}

void storage() {
  const auto root = scratch(L"multitap-print-store");
  struct Cleanup { std::filesystem::path root; ~Cleanup() { RemoveDirectoryW((root / L"linked").c_str()); std::error_code e; std::filesystem::remove_all(root, e); } } cleanup{root};
  auto budget = std::make_shared<PrintBudget>();
  {
    PrintJobStore store(root / L"print", budget, false);
    auto file = store.create();
    require(file && jobFiles(root / L"print") == 1 && budget->jobs == 1, "A document file was not created in the folder");
    const std::vector<uint8_t> abc{'a', 'b', 'c'};
    require(file->append(abc.data(), abc.size()) && file->size() == 3 && budget->bytes == 3, "A document file did not take its bytes");
    std::array<uint8_t, 3> back{}; require(file->read(0, back.data(), 3) && std::equal(back.begin(), back.end(), abc.begin()), "A document file did not read back");
    require(!file->read(1, back.data(), 3) && !file->read(4, back.data(), 0), "A read past the end succeeded");
    require(file->finish() == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "The document digest is wrong");
    file.reset();
    require(jobFiles(root / L"print") == 0 && budget->jobs == 0 && budget->bytes == 0, "A released document file stayed on disk or in the budget");
  }
  // A power loss leaves a document behind: only exact job names are swept.
  { WinHandle stale(CreateFileW((root / L"print" / L"job-0123456789abcdef0123456789abcdef.pdf").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)); require(stale.value != INVALID_HANDLE_VALUE, "Stale fixture"); }
  { WinHandle other(CreateFileW((root / L"print" / L"keep.pdf").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)); require(other.value != INVALID_HANDLE_VALUE, "Other fixture"); }
  require(PrintJobStore::sweep(root / L"print") == 0 && jobFiles(root / L"print") == 1, "An untrusted folder was swept");
  require(PrintJobStore::sweep(root / L"print", false) == 1 && jobFiles(root / L"print") == 0 && std::filesystem::exists(root / L"print" / L"keep.pdf"), "The sweep removed the wrong files");
  // The folder (or a folder on the way) being a junction is refused.
  std::filesystem::create_directories(root / L"target");
  require(junction(root / L"linked", root / L"target"), "Junction fixture");
  bool refused = false; try { PrintJobStore linked(root / L"linked", budget, false); } catch (...) { refused = true; }
  require(refused, "A junction folder was used for documents");
  refused = false; try { PrintJobStore below(root / L"linked" / L"print", budget, false); } catch (...) { refused = true; }
  require(refused && !std::filesystem::exists(root / L"target" / L"print"), "A junction on the way was followed");
}

SOCKET connectTo(uint16_t port) {
  SOCKET client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in address{}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_LOOPBACK); address.sin_port = htons(port);
  if (client == INVALID_SOCKET || connect(client, reinterpret_cast<sockaddr*>(&address), sizeof(address))) { if (client != INVALID_SOCKET) closesocket(client); return INVALID_SOCKET; }
  return client;
}
bool sendAll(SOCKET socket, const std::vector<uint8_t>& bytes) {
  size_t at = 0; while (at < bytes.size()) { const int sent = send(socket, reinterpret_cast<const char*>(bytes.data() + at), int(std::min<size_t>(bytes.size() - at, 65536)), 0); if (sent <= 0) return false; at += size_t(sent); }
  return true;
}

void listener() {
  // A refused peer is recorded at most once a minute (any local program can connect to the port).
  { PrintListener quiet;
    require(quiet.noteRejected(1000) && !quiet.noteRejected(2000) && !quiet.noteRejected(60999) && quiet.noteRejected(61000) && !quiet.noteRejected(61001), "Refused peers were not throttled"); }
  const auto root = scratch(L"multitap-print-listener");
  struct Cleanup { std::filesystem::path root; ~Cleanup() { std::error_code e; std::filesystem::remove_all(root, e); } } cleanup{root};
  auto budget = std::make_shared<PrintBudget>();
  PrintJobStore store(root / L"print", budget, false);
  std::mutex mutex; std::condition_variable changed; std::vector<PrintJob> jobs; std::vector<std::string> skips; DWORD owner = 0; bool trust = true;
  PrintListener::Access access;
  access.trusted = [&](SOCKET socket) { std::lock_guard lock(mutex); owner = printLoopbackPeerProcess(socket); return trust; };
  access.title = [] { return printTitle(L"Report"); };
  access.file = [&] { return store.create(); };
  PrintListener server;
  const auto port = server.start(access, [&](PrintJob job) { std::lock_guard lock(mutex); jobs.push_back(std::move(job)); changed.notify_all(); },
                                 [&](const char* reason) { std::lock_guard lock(mutex); skips.emplace_back(reason); changed.notify_all(); }, budget);
  require(port != 0, "The loopback listener did not start");
  // Another listener cannot take the same port (exclusive address use).
  SOCKET squatter = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP); BOOL reuse = TRUE; setsockopt(squatter, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
  sockaddr_in same{}; same.sin_family = AF_INET; same.sin_addr.s_addr = htonl(INADDR_LOOPBACK); same.sin_port = htons(port);
  require(bind(squatter, reinterpret_cast<sockaddr*>(&same), sizeof(same)) != 0, "Another socket could bind the print port"); closesocket(squatter);

  std::vector<uint8_t> pdf(300000); for (size_t i = 0; i < pdf.size(); ++i) pdf[i] = uint8_t((i * 31) ^ (i >> 7));
  SOCKET client = connectTo(port); require(client != INVALID_SOCKET, "Connect to the listener");
  require(sendAll(client, pdf), "Send a document"); shutdown(client, SD_SEND);
  const auto deliveryDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  { std::unique_lock lock(mutex); require(changed.wait_until(lock, deliveryDeadline, [&] { return !jobs.empty(); }), "The document was not delivered"); }
  closesocket(client);
  {
    std::lock_guard lock(mutex);
    require(owner == GetCurrentProcessId(), "The connection's owning process was not found");
    auto& job = jobs.front();
    require(job.size == pdf.size() && job.sha256 == sha256(pdf) && job.title == "Report" && job.id.size() == 32, "The delivered document is wrong");
    std::vector<uint8_t> back(pdf.size()); require(job.read(0, back.data(), back.size()) && back == pdf, "The kept document differs");
    require(budget->jobs == 1 && budget->bytes == pdf.size(), "The budget does not count the waiting document");
    jobs.clear();
  }
  // Delivery can notify before receive() drops its own shared file reference.
  // Observe actual release within the original delivery deadline, not a scheduler race.
  while (std::chrono::steady_clock::now() < deliveryDeadline && (budget->jobs != 0 || jobFiles(root / L"print") != 0)) Sleep(1);
  require(budget->jobs == 0 && jobFiles(root / L"print") == 0, "A delivered and released document stayed");
  // An untrusted peer is closed unread; an empty connection is no document.
  { std::lock_guard lock(mutex); trust = false; }
  client = connectTo(port); sendAll(client, {1, 2, 3}); shutdown(client, SD_SEND);
  char one = 0; const int answer = recv(client, &one, 1, 0); closesocket(client);
  require(answer <= 0, "An untrusted peer got a reply");
  { std::lock_guard lock(mutex); trust = true; }
  client = connectTo(port); shutdown(client, SD_SEND); recv(client, &one, 1, 0); closesocket(client);
  Sleep(300);
  { std::lock_guard lock(mutex); require(jobs.empty() && skips.empty(), "An untrusted or empty connection became a document"); }
  // The real spooler check never trusts this test process.
  require(!printTrustedSpooler(GetCurrentProcessId()) && !printTrustedSpooler(0), "A user process was trusted as the spooler");
  server.stop();
  require(connectTo(port) == INVALID_SOCKET, "The port stayed open after stop");
}

// Read-only queries of this machine's spooler (reported, never changed).
void probes() {
  const bool spooler = printSpoolerProcessId() != 0, driver = printDriverInstalled(), monitor = printMonitorInstalled();
  std::cout << "{\"spoolerRunning\":" << (spooler ? "true" : "false") << ",\"pdfDriver\":" << (driver ? "true" : "false") << ",\"tcpMonitor\":" << (monitor ? "true" : "false") << "}\n";
  require(printRedirectionAvailable() == (spooler && driver && monitor), "The capability does not match the probes");
  const auto fields = printCapabilityFields();
  const bool ready = spooler && driver && monitor;
  require((fields.find("printProtocol") != std::string::npos) == ready && (fields.find("printUnavailableReason") != std::string::npos) == !ready, "The capability field does not match");
  // The reason is told apart: a stopped spooler, or a missing driver or port monitor.
  require(std::string(printUnavailableReason(true, true, true)).empty(), "A ready machine gave a reason");
  require(std::string(printUnavailableReason(false, true, true)) == "print_spooler_unavailable" && std::string(printUnavailableReason(false, false, false)) == "print_spooler_unavailable", "A stopped spooler was not named first");
  require(std::string(printUnavailableReason(true, false, true)) == "print_driver_unavailable" && std::string(printUnavailableReason(true, true, false)) == "print_driver_unavailable", "A missing driver or monitor was not named");
  require(fields == (ready ? std::string(",\"printProtocol\":\"print-v1\"") : std::string(",\"printUnavailableReason\":\"") + printUnavailableReason(spooler, spooler && driver, spooler && monitor) + "\""), "The capability fields are not the exact JSON fragment");
  if (spooler) { const auto printers = printLocalPrinters(); const auto ports = printLocalPorts(); require(!ports.empty() || printers.empty(), "Ports were unreadable"); }
}
}  // namespace

// print-hold-v1: which documents go again after a lost channel, and in which order.
void holdCore() {
  Wire wire; int installs = 0, removes = 0;
  PrintSessionCore core(session, wire.send(), {[&] { ++installs; return PrintSetup::ready; }, [&] { ++removes; }});
  const auto say = [&](const std::string& text) { require(core.message(JsonParser::parse(text)), "A message was refused"); };
  const auto jobs = [&] { std::vector<std::string> out; for (const auto& value : wire.take()) if (value.get("type").string() == "print.job") out.push_back(value.get("jobId").string()); return out; };
  const std::vector<uint8_t> brief(1500, 7), large(5000, 9);
  say(ready(session, 1024, 2, 1 << 20));
  // Sent to their ends: one confirmed by its last acknowledgement, one by a result, one declined, one not at all.
  for (const auto* id : {"acked", "result", "cancelled", "open"}) core.offer(memoryJob(id, brief));
  core.pump(); require(jobs() == std::vector<std::string>({"acked", "result", "cancelled", "open"}), "Four small documents were not sent");
  say(R"({"type":"print.ack","jobId":"acked","offset":1500})"); say(R"({"type":"print.ack","jobId":"open","offset":1024})");
  say(R"({"type":"print.result","jobId":"result","result":"saved"})"); say(R"({"type":"print.cancel","jobId":"cancelled"})");
  core.offer(memoryJob("half", large)); core.offer(memoryJob("waiting", brief)); core.pump(); say(R"({"type":"print.ack","jobId":"half","offset":1024})"); core.pump();
  require(jobs() == std::vector<std::string>({"half"}) && core.unsent() == 1, "A waiting document was announced early");
  require(core.detach() == 2 && core.installed() && !core.ready() && core.unsent() == 1 && installs == 1 && removes == 0, "The printer did not stay, or the wrong documents wait");
  core.pump(); require(wire.take().empty(), "Something was sent without a channel");
  core.offer(memoryJob("meanwhile", brief));
  say(ready(session, 1024, 8, 1 << 20)); core.pump(); require(installs == 1, "The printer was made twice");
  auto sent = wire.take(); std::vector<std::string> order; std::map<std::string, std::vector<uint8_t>> bytes; unsigned queues = 0;
  for (const auto& value : sent) {
    const auto type = value.get("type").string(), id = value.get("jobId").string();
    if (type == "print.queue") ++queues;
    if (type == "print.job") order.push_back(id);
    if (type == "print.chunk") { require(value.get("offset").number() == double(bytes[id].size()), "A document did not begin at its beginning"); const auto part = decode(value.get("data").string()); bytes[id].insert(bytes[id].end(), part.begin(), part.end()); }
    if (type == "print.end") require(value.get("sha256").string() == sha256(bytes[id]), "Another document arrived");
  }
  require(queues == 1 && order == std::vector<std::string>({"open", "half", "waiting", "meanwhile"}) && bytes["half"] == large, "The documents did not go again in their order");
  // Nothing confirms them (an earlier server keeps the last acknowledgement to itself): they give way when the room is
  // needed, and after a while they count as arrived.
  bool full = false;
  {
    Wire other; PrintSessionCore crowded(session, other.send(), {[] { return PrintSetup::ready; }, [] { }, [&] { return full; }}); crowded.endedYield = std::chrono::milliseconds(40);
    require(crowded.message(JsonParser::parse(ready(session, 1024, 8, 1 << 20))), "The second core was refused"); crowded.offer(memoryJob("first", brief)); crowded.pump(); Sleep(60); crowded.offer(memoryJob("second", brief)); crowded.pump();
    full = true; crowded.pump(); require(crowded.detach() == 1, "Only the older document gives way");
  }
  core.endedKeep = std::chrono::milliseconds(40); Sleep(60); core.pump(); require(core.detach() == 0 && core.unsent() == 0, "Documents that arrived long ago would go again");
  // A document that loses channel after channel is given up, and said.
  say(ready(session, 1024, 2, 1 << 20)); wire.take(); core.offer(memoryJob("heavy", large));
  for (uint32_t loss = 1; loss < printMaxLosses; ++loss) { core.pump(); require(core.detach() == 1, "A document was given up early"); say(ready(session, 1024, 2, 1 << 20)); }
  core.pump(); require(core.detach() == 0 && core.busy(), "A document went on losing channels"); say(ready(session, 1024, 2, 1 << 20)); wire.take(); core.pump();
  sent = wire.take(); require(sent.size() == 1 && sent[0].get("type").string() == "print.skipped" && sent[0].get("reason").string() == "print_job_failed", "The given-up document was not said");
  core.closed(); require(removes == 1, "The printer stayed after the end");
}
// The controller over a lost channel: the printer stays, what is printed meanwhile waits, and every end still ends.
struct HeldPrinter {
  FakeSpooler spooler; std::mutex mutex; std::vector<Json> sent; std::vector<bool> ends; int claims = 0, releases = 0; bool asked = false, owned = false; std::pair<uint32_t, uint32_t> released{0, 0};
  std::shared_ptr<PrintRedirection> made = std::make_shared<PrintRedirection>(); PrintRedirection& printer = *made; std::unique_ptr<SessionPrinter> bridge;
  // `bridgeWait`: the printer begins and ends through the service bridge's side, whose ends wait so long at most.
  explicit HeldPrinter(std::chrono::milliseconds hold = printHold, std::chrono::milliseconds bridgeWait = {}) {
    PrintRedirection::Options options; options.spooler = spooler.access(); options.userSid = [](DWORD) { return std::optional<std::wstring>(userSid); };
    options.storage = std::filesystem::temp_directory_path() / (L"multitap-print-hold-" + std::to_wstring(GetCurrentProcessId())); options.secureStorage = false; options.hold = hold;
    options.defaultPrinter = [this](DWORD, const char* op, const service_workers::DriveCleanupPermit* owner) { std::lock_guard lock(mutex); if (!std::strcmp(op, "prepare")) asked = !spooler.hasPrinter(printQueueName); if (!std::strcmp(op, "claim")) ++claims; printDefaultDetail() = {}; if (!std::strcmp(op, "release")) { ++releases; owned = owner != nullptr; printDefaultDetail().reason = released.second; return released.first; } return uint32_t(0); };
    options.send = [this](const std::string& text) { std::lock_guard lock(mutex); sent.push_back(JsonParser::parse(text)); return true; };
    const auto ending = [this](bool transient) { std::lock_guard lock(mutex); ends.push_back(transient); };
    if (bridgeWait.count()) { bridge = std::make_unique<SessionPrinter>(made, bridgeWait); bridge->onEnded(ending); PrintEndOrderTestAccess::next(*bridge, [options](PrintRedirection& value) { PrintEndOrderTestAccess::begin(value, session, options); }); require(eventually([this] { return printer.active(); }), "The bridge's printer did not begin"); }
    else { printer.onEnded(ending); PrintEndOrderTestAccess::begin(printer, session, std::move(options)); }
    say(ready(session, 1024, 2, 1 << 20)); require(saw("print.queue"), "The printer was not made");
  }
  void say(const std::string& frame) { PrintEndOrderTestAccess::receive(printer, frame); }
  void print(const std::string& id, size_t size) { PrintEndOrderTestAccess::print(printer, memoryJob(id, std::vector<uint8_t>(size, 5))); }
  static bool eventually(const std::function<bool()>& condition) { for (int i = 0; i < 400; ++i) { if (condition()) return true; Sleep(10); } return condition(); }
  size_t count(const std::string& type, const std::string& id = {}) { std::lock_guard lock(mutex); return size_t(std::count_if(sent.begin(), sent.end(), [&](const Json& value) { return value.get("type").string() == type && (id.empty() || value.get("jobId").string() == id); })); }
  bool saw(const std::string& type, const std::string& id = {}, size_t times = 1) { return eventually([&] { return count(type, id) == times; }); }
  bool ended(const std::vector<bool>& wanted) { return eventually([&] { std::lock_guard lock(mutex); return ends == wanted; }); }
  bool held() { return eventually([&] { return PrintEndOrderTestAccess::held(printer); }); }
  bool attach() { return PrintEndOrderTestAccess::attach(printer); }
  bool gone() { return eventually([&] { std::lock_guard lock(mutex); return releases == 1; }); }
};
// What a session left behind: the default goes back before the printer goes, and both wait for the user.
void leftovers() {
  using L = PrintLeftovers; const std::wstring other = L"S-1-5-21-9-9-9-1002"; const auto code = [](DefaultPrinterResult value) { return uint32_t(value); };
  struct Left {
    FakeSpooler spooler; std::optional<PrintUser> user; std::wstring made = userSid; uint32_t answer = 0, reason = 0; int recovers = 0, waits = 0, documents = 0; bool thereAtRecovery = false, ending = false; std::function<void()> onWait;
    Left() { spooler.printers = {{L"Office", L"LPT1:", L"Other"}, {printQueueName, L"Multitap_Print_50000", printDriverName}}; spooler.ports = {L"LPT1:", L"Multitap_Print_50000"}; }
    PrintLeftoverAccess access() {
      PrintLeftoverAccess value; value.spooler = spooler.access(); value.spooler.madeFor = [this](const std::wstring&, const std::wstring& sid) { return made.empty() ? std::nullopt : std::optional<bool>(sid == made); };
      value.user = [this] { return user; }; value.recover = [this](DWORD) { ++recovers; thereAtRecovery = spooler.hasPrinter(printQueueName); printDefaultDetail().reason = reason; return answer; };
      value.documents = [this] { ++documents; return 0u; }; value.wait = [this](DWORD) { ++waits; if (onWait) onWait(); return ending; }; return value;
    }
    bool gone() const { return !spooler.hasPrinter(printQueueName) && !spooler.hasPort(L"Multitap_Print_50000") && spooler.hasPrinter(L"Office") && spooler.hasPort(L"LPT1:"); }
    bool waiting() const { return spooler.hasPrinter(printQueueName) && spooler.printers.back().port == L"nul:" && !spooler.hasPort(L"Multitap_Print_50000") && spooler.hasPrinter(L"Office"); }
  };
  const PrintUser me{2, userSid}, somebody{3, other};
  // After a crash or an update with the user signed in: first the default, then the printer.
  { Left left; left.user = me; left.answer = code(DefaultPrinterResult::recovered); require(settlePrintLeftovers(left.access(), true) == L::settled && left.thereAtRecovery && left.gone() && left.documents == 1, "The printer went before the default came back"); }
  // Windows started again in a session: nobody is signed in. The printer waits off its port, and goes at the sign-in.
  { Left left; require(settlePrintLeftovers(left.access(), true) == L::nobody && left.waiting() && !left.recovers && left.documents == 1, "The printer did not wait for its user");
    left.user = me; left.answer = code(DefaultPrinterResult::recovered); require(settlePrintLeftovers(left.access(), false) == L::settled && left.thereAtRecovery && left.gone() && left.documents == 1, "The printer stayed after the sign-in"); }
  // Somebody else signs in first: it waits on. With nothing written down the user's own printer goes as well.
  { Left left; left.user = somebody; require(settlePrintLeftovers(left.access(), true) == L::waiting && left.waiting(), "Another user's sign-in took the printer"); left.user = me; require(settlePrintLeftovers(left.access(), false) == L::settled && left.gone(), "A printer without a record stayed"); }
  // This user's default came back, the printer there is somebody else's: it waits for them. One that names nobody goes with the record about it, and stays without.
  { Left left; left.user = somebody; left.answer = code(DefaultPrinterResult::recovered); require(settlePrintLeftovers(left.access(), true) == L::waiting && left.recovers == 1 && left.waiting(), "Another user's printer went with this user's record"); left.user = me; require(settlePrintLeftovers(left.access(), false) == L::settled && left.gone(), "Its own user did not get rid of it"); }
  for (const bool settled : {true, false}) { Left left; left.made.clear(); left.user = me; left.answer = settled ? code(DefaultPrinterResult::recovered) : 0; require(settlePrintLeftovers(left.access(), true) == (settled ? L::settled : L::waiting) && (settled ? left.gone() : left.waiting()), "A printer that names nobody"); }
  {
    PSECURITY_DESCRIPTOR made = nullptr; require(ConvertStringSecurityDescriptorToSecurityDescriptorW(printerSecurityDescriptor(userSid).c_str(), SDDL_REVISION_1, &made, nullptr), "The descriptor"); PACL dacl = nullptr; BOOL present = FALSE, defaulted = FALSE; GetSecurityDescriptorDacl(made, &present, &dacl, &defaulted);
    const auto mine = printMadeFor(dacl, userSid), theirs = printMadeFor(dacl, other); LocalFree(made); require(mine == true && theirs == false && !printMadeFor(nullptr, userSid), "Whose printer it is");
    require(ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;SWRC;;;WD)(A;;LCSWSDRCWDWO;;;SY)", SDDL_REVISION_1, &made, nullptr), "The second descriptor"); GetSecurityDescriptorDacl(made, &present, &dacl, &defaulted); const auto nobody = printMadeFor(dacl, userSid); LocalFree(made); require(!nobody, "A printer for everyone has an owner");
  }
  // A busy record is asked again; a refusal that stays does not keep the printer.
  { Left left; left.user = me; left.answer = code(DefaultPrinterResult::failed); left.reason = uint32_t(DefaultFailure::recordUnreadable); left.onWait = [&] { left.answer = code(DefaultPrinterResult::recovered); left.reason = 0; };
    require(settlePrintLeftovers(left.access(), false) == L::settled && left.recovers == 2 && left.gone(), "A busy record was not asked again"); }
  { Left left; left.user = me; left.answer = code(DefaultPrinterResult::failed); left.reason = uint32_t(DefaultFailure::restoreRefused); require(settlePrintLeftovers(left.access(), false) == L::again && left.recovers == 3 && left.waiting(), "A refusal was not asked again later"); require(settlePrintLeftovers(left.access(), false, false) == L::settled && left.recovers == 6 && left.gone(), "A refusal kept the printer for good"); }
  // The user is just signing out: the next look finds nobody, and the printer waits. So it does when nobody can say what printers there are.
  { Left left; left.user = me; left.answer = code(DefaultPrinterResult::failed); left.reason = uint32_t(DefaultFailure::helperFailed); left.onWait = [&] { left.user.reset(); }; require(settlePrintLeftovers(left.access(), false) == L::nobody && left.waiting(), "A sign-out lost the printer"); }
  { Left left; left.user = me; left.answer = code(DefaultPrinterResult::failed); left.reason = uint32_t(DefaultFailure::spoolerStopped); for (const bool patient : {true, false}) require(settlePrintLeftovers(left.access(), false, patient) == L::again && left.waiting(), "A silent spooler lost the printer"); }
  { Left left; left.user = me; left.answer = code(DefaultPrinterResult::failed); left.ending = true; require(settlePrintLeftovers(left.access(), false) == L::again && left.recovers == 1, "The end of the service was not noticed"); }
  // A printer nobody can take off its port does not stay on it. One somebody renamed goes as before.
  { Left left; left.spooler.quarantineError = ERROR_ACCESS_DENIED; require(settlePrintLeftovers(left.access(), true) == L::nobody && left.gone(), "A printer stayed on a port nobody listens on"); }
  { Left left; left.spooler.printers.back().name = L"Renamed"; require(settlePrintLeftovers(left.access(), true) == L::nobody && !left.spooler.hasPrinter(L"Renamed") && !left.spooler.hasPort(L"Multitap_Print_50000"), "A renamed printer waited"); }
  // The settings have no home for a reason that does not pass: the printer goes at once.
  { Left left; left.user = me; left.answer = code(DefaultPrinterResult::failed); left.reason = uint32_t(DefaultFailure::recordNotWritten); require(settlePrintLeftovers(left.access(), false) == L::settled && left.gone(), "A lasting failure kept the printer"); }
  // When the next look comes: soon after a reason that passes, later when it lasts, by itself not at all otherwise.
  for (const auto seen : {L::settled, L::live, L::nobody, L::waiting}) require(printLeftoverRest(seen, true, 1) == INFINITE, "A look nobody asked for");
  require(printLeftoverRest(L::again, true, 1) == 15000 && printLeftoverRest(L::again, true, printLeftoverLooks) == 60000 && printLeftoverRest(L::again, false, 1) == 2000 && printLeftoverRest(L::again, false, 45) == 60000, "The time until the next look");
  // A session has its printer: nothing is left over, and only documents that nobody has open go.
  { Left left; left.user = me; printQueueTurn().live = true; const auto seen = settlePrintLeftovers(left.access(), true); printQueueTurn().live = false; require(seen == L::live && !left.recovers && left.documents == 1 && left.spooler.hasPort(L"Multitap_Print_50000"), "A live printer was taken for a leftover"); }
  // The session's own end with the user signed out: the printer waits, is looked at again, and the next session makes its own.
  for (const auto reason : {DefaultFailure::noSession, DefaultFailure::helperFailed, DefaultFailure::restoreRefused, DefaultFailure::recordNotWritten}) {
    HeldPrinter p; { std::lock_guard lock(p.mutex); p.released = {code(DefaultPrinterResult::failed), uint32_t(reason)}; } require(printQueueTurn().live, "A session's printer is not known"); printLeftoversDue() = false; (void)WaitForSingleObject(printLeftoversEvent(), 0);
    p.printer.stop(); const bool waits = reason != DefaultFailure::recordNotWritten; require(!printQueueTurn().live && printLeftoversDue() == waits && (WaitForSingleObject(printLeftoversEvent(), 0) == WAIT_OBJECT_0) == waits, "The later look");
    require(p.spooler.hasPrinter(printQueueName) == waits && p.spooler.ports.empty() && (!waits || p.spooler.printers.back().port == L"nul:"), "The printer of a user who is signed out");
    PrintQueueKeeper next(p.spooler.access()); require(next.install(userSid, 51009) == PrintSetup::ready && p.spooler.printers.size() == 1 && p.spooler.printers.back().port == L"Multitap_Print_51009", "A waiting printer stopped the next session");
  }
}
void holdController() {
  {
    HeldPrinter p; p.print("long", 5000); require(p.saw("print.chunk", "long", 2), "The document did not begin");
    p.say(printAway); p.say(printClosed); require(p.ended({true}) && p.held(), "The printer is not held");
    p.print("later", 100); Sleep(60); require(p.count("print.job") == 1, "Something was sent without a channel");
    // A dial that fails changes nothing.
    require(p.attach(), "The next channel was not taken"); p.say(printClosed); require(p.ended({true, true}) && p.held(), "A failed dial ended the hold");
    require(p.attach() && !p.attach(), "One channel was taken twice"); p.say(ready(session, 1024, 8, 1 << 20));
    require(p.saw("print.end", "long") && p.saw("print.end", "later") && p.count("print.job", "long") == 2 && p.count("print.job", "later") == 1 && p.count("print.queue") == 2, "The documents did not go on");
    // What the client said last counts, also when it came together with the end.
    p.say(R"({"type":"print.ack","jobId":"long","offset":5000})"); p.say(R"({"type":"print.result","jobId":"later","result":"printed"})"); p.say(printClosed);
    require(p.ended({true, true, true}) && p.held() && p.attach(), "The second loss was not held"); p.say(ready(session, 1024, 8, 1 << 20)); require(p.saw("print.queue", "", 3), "The second channel is not served"); Sleep(60);
    require(p.count("print.job") == 3, "A document the client has went again");
    { std::lock_guard lock(p.mutex); require(p.asked, "The default was not asked for before the queue was there"); require(p.claims == 1 && p.releases == 0, "The default printer changed hands while the printer stayed"); }
    require(p.spooler.hasPrinter(printQueueName), "The printer went with a channel");
    // The session ends while the printer waits.
    p.say(printClosed); require(p.held(), "The third loss was not held"); const auto at = GetTickCount64(); p.printer.stop();
    require(GetTickCount64() - at < 2000 && p.gone() && !p.spooler.hasPrinter(printQueueName) && p.spooler.ports.empty() && p.ends.size() == 4, "The printer stayed after the session");
  }
  {
    HeldPrinter p(std::chrono::milliseconds(120)); p.print("first", 5000); require(p.saw("print.job", "first"), "The document did not begin"); p.say(printClosed); require(p.held(), "The printer is not held"); p.print("second", 100);
    require(p.gone() && p.ended({true}) && !p.attach(), "The hold did not end"); p.printer.stop(); require(!p.spooler.hasPrinter(printQueueName) && PrintEndOrderTestAccess::carried(p.printer) == 1, "A printer or a document's loss was left behind");
  }
  for (const auto& last : {std::pair<const char*, bool>{printRevoked, false}, {R"({"type":"print.error","reason":"print_timeout"})", true}, {R"({"type":"print.nonsense"})", true}}) {
    HeldPrinter p; p.say(last.first); if (std::string(last.first).find("nonsense") != std::string::npos) { Sleep(30); p.say(printClosed); require(p.held(), "An unknown message ended the printer"); continue; }
    require(p.ended({last.second}) && p.gone() && !PrintEndOrderTestAccess::held(p.printer), "A final end was held");
  }
}

// A Print Spooler that hangs: a call to it returns when it goes on, or when its process has ended. No call is held longer than `longest`,
// so a caller that waits with it fails its own check instead of holding this whole program.
struct HungSpooler {
  static constexpr DWORD longest = 12000;
  WinHandle goesOn{CreateEventW(nullptr, TRUE, FALSE, nullptr)}, ended{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
  std::atomic<bool> hangs{false}; std::atomic<int> asked{0}, held{0};
  bool running() const { return WaitForSingleObject(ended.value, 0) != WAIT_OBJECT_0; }
  bool call() { ++asked; if (hangs) { ++held; const HANDLE either[]{goesOn.value, ended.value}; WaitForMultipleObjects(2, either, FALSE, longest); --held; } return running(); }
  PrintCheckAccess access() {
    PrintCheckAccess value; value.spooler = [] { return DWORD(1234); }; value.driver = [this] { return call(); }; value.monitor = [this] { return running(); };
    value.watch = [this](DWORD) { HANDLE copy = nullptr; DuplicateHandle(GetCurrentProcess(), ended.value, GetCurrentProcess(), &copy, SYNCHRONIZE, FALSE, 0); return copy; }; return value;
  }
};
// The capability report beside such a spooler. It is built on the only thread that sends on the Host's channel: held there, no report went out
// any more, and the Broker refused every connection to the desktop.
void hungReport() {
  HungSpooler spooler; const auto access = spooler.access(); PrintAvailability availability; uint64_t now = 1000000, took = 0;
  const auto report = [&](uint64_t later) { now += later; const auto at = GetTickCount64(); const char* reason = availability.reason(now, access, false); took = GetTickCount64() - at; return std::string(reason ? reason : "unknown"); };
  require(report(0).empty(), "An ordinary spooler's answer was not in the report that asked it");
  spooler.hangs = true;
  require(report(PrintAvailability::offeredMaxAgeMs).empty() && took < 5000, "A spooler that hangs held the report back");
  for (int i = 0; i < 3; ++i) require(report(PrintAvailability::offeredMaxAgeMs).empty() && took < 500, "The next report waited for the same question");
  require(spooler.asked == 2, "A spooler that hangs was asked again before it answered");
  // Its process is ended: what the question brings back then is about nothing that runs. The one that runs next is asked with the next report.
  spooler.hangs = false; SetEvent(spooler.ended.value); require(HeldPrinter::eventually([&] { return spooler.held == 0; }), "The question outlived its spooler"); Sleep(100);
  ResetEvent(spooler.ended.value); require(report(10000).empty() && spooler.asked == 3, "A spooler that was started again was not asked, or an ended one's answer was told");
  // A Host that starts beside it knows nothing yet, and says nothing; the answer is told when it is there.
  HungSpooler other; other.hangs = true; const auto fresh = other.access(); PrintAvailability first;
  require(!first.reason(now, fresh, false) && printCapabilityFields(nullptr).empty(), "Something was said about a spooler that never answered");
  other.hangs = false; SetEvent(other.goesOn.value); require(HeldPrinter::eventually([&] { const char* reason = first.reason(now, fresh, false); return reason && !*reason; }) && other.asked == 1, "The late answer was not told");
}
uint64_t timed(const std::function<void()>& body) { const auto at = GetTickCount64(); body(); return GetTickCount64() - at; }
// The end of a stream whose printer such a spooler holds: whoever ends it goes on, and the next stream's printer comes after this one.
void hungEnd() {
  const std::chrono::milliseconds wait(700);
  { HeldPrinter p(printHold, wait); p.bridge->stop(); require(!p.spooler.hasPrinter(printQueueName) && p.spooler.ports.empty() && !printQueueTurn().live, "An ordinary end returned before the printer was gone"); }
  HungSpooler hung; HeldPrinter p(printHold, wait); p.spooler.removal = [&] { hung.call(); }; hung.hangs = true;
  require(timed([&] { p.bridge->stop(); }) < 3000 && hung.held == 1, "The end of the stream waited for a spooler that hangs");
  require(timed([&] { p.bridge->stop(); }) < 300, "The end waited once more");
  std::atomic<int> begun{0}; std::atomic<bool> after{false}; const auto next = [&](PrintRedirection&) { after = !p.spooler.hasPrinter(printQueueName) && p.spooler.ports.empty(); ++begun; };
  require(timed([&] { PrintEndOrderTestAccess::next(*p.bridge, next); p.bridge->stop(); }) < 300 && !begun, "A stream that came and went waited for the earlier printer");
  require(timed([&] { PrintEndOrderTestAccess::next(*p.bridge, next); }) < 300, "The next stream waited for the earlier printer"); Sleep(100); require(!begun, "Two printers at a time");
  SetEvent(hung.goesOn.value); require(HeldPrinter::eventually([&] { return begun == 1; }) && after, "The next printer did not come, or came before the earlier one was gone");
}
// The service ends beside it: neither the bridge nor the service waits, and the bridge that goes hears nothing more.
void hungClose() {
  const std::chrono::milliseconds wait(700); service_workers::ServiceLifetime service; const auto owners = [] { return service_workers::current()->poll().outstandingCleanupOwners; };
  { HeldPrinter p(printHold, wait); require(owners() == 1, "The printer took no leave to give the default back at the service's end"); service.closeAdmission(); p.bridge->close(); require(p.owned && !owners() && !p.spooler.hasPrinter(printQueueName), "The service's end did not take its printer along"); }
}
void hungCloseHeld() {
  const std::chrono::milliseconds wait(700); service_workers::ServiceLifetime service; HungSpooler hung; HeldPrinter p(printHold, wait); p.spooler.removal = [&] { hung.call(); }; hung.hangs = true;
  service.closeAdmission(); require(timed([&] { p.bridge->close(); }) < 3000 && hung.held == 1, "The bridge waited for a spooler that hangs");
  require(timed([&] { service.drain([](const service_workers::DrainFacts&) {}); }) < 1000 && hung.held == 1, "The service's end waited for a spooler that hangs");
  PrintEndOrderTestAccess::end(p.printer, true); { std::lock_guard lock(p.mutex); require(p.ends.empty(), "A bridge that is gone was called"); }
  const std::weak_ptr<PrintRedirection> left = p.made; p.bridge.reset(); SetEvent(hung.goesOn.value);
  require(HeldPrinter::eventually([&] { return left.use_count() == 1; }) && !p.spooler.hasPrinter(printQueueName) && p.spooler.ports.empty(), "The printer did not go when the spooler went on");
}
// The look at what earlier sessions left, held by such a spooler while the service ends.
void hungSweep() {
  HungSpooler hung; hung.hangs = true; FakeSpooler spooler; WinHandle stop(CreateEventW(nullptr, TRUE, FALSE, nullptr)); auto alive = std::make_shared<int>(1); const std::weak_ptr<int> left = alive; printLeftoversDue() = true;
  auto sweep = std::make_unique<PrintLeftoverSweep>();
  sweep->start(stop.value, [&, alive](const std::function<bool(DWORD)>& wait) {
    PrintLeftoverAccess access; access.spooler = spooler.access(); access.spooler.printers = [&, alive] { hung.call(); return std::vector<PrintPrinterEntry>{}; };
    access.user = [] { return std::optional<PrintUser>{}; }; access.recover = [](DWORD) { return 0u; }; access.documents = [] { return 0u; }; access.wait = wait; return access; });
  alive.reset(); require(HeldPrinter::eventually([&] { return hung.held == 1; }), "The look did not begin"); SetEvent(stop.value);
  require(timed([&] { sweep.reset(); }) < uint64_t(SessionPrinter::endWait.count()) + 3000 && hung.held == 1, "The service's end waited for the look at earlier printers");
  SetEvent(hung.goesOn.value); require(HeldPrinter::eventually([&] { return left.expired(); }), "The look that was left behind did not end");
}

int main(int argc, char** argv) {
  const bool endOnly = argc == 2 && std::strcmp(argv[1], "--end-order-only") == 0;
  if (argc != 1 && !endOnly) return 2;
  WSADATA data{}; if (!endOnly && WSAStartup(MAKEWORD(2, 2), &data)) return 2;
  const struct { const char* name; void (*run)(); } cases[] = {{"grant", grant}, {"titles", titles}, {"security", security}, {"lifecycle", lifecycle}, {"session-core", sessionCore}, {"session-unsent", sessionUnsent},
                                                                {"session-limits", sessionLimits}, {"storage", storage}, {"listener", listener}, {"hold-core", holdCore}, {"hold-controller", holdController}, {"leftovers", leftovers}, {"probes", probes},
                                                                {"hung-report", hungReport}, {"hung-end", hungEnd}, {"hung-close", hungClose}, {"hung-close-held", hungCloseHeld}, {"hung-sweep", hungSweep},
                                                                {"end-revoked", endRevoked}, {"end-sticky", endSticky}, {"end-transient", endTransient}, {"end-local", endLocal}};
  unsigned passed = 0, failed = 0;
  for (const auto& value : cases) {
    if (endOnly && std::strncmp(value.name, "end-", 4) != 0) continue;
    try { value.run(); ++passed; } catch (const std::exception& error) { ++failed; std::cerr << value.name << ": " << error.what() << '\n'; }
  }
  std::cout << "{\"kind\":\"print-v1\",\"passed\":" << passed << ",\"failed\":" << failed << ",\"checks\":" << checks << ",\"spooler\":\"substituted\",\"printersChanged\":false}\n";
  if (!endOnly) WSACleanup();
  return failed ? 1 : 0;
}
