#pragma once
// print-v1 (docs/remote-session-protocol.md "Printing"): streaming printer
// redirection, like RDP Easy Print / Horizon integrated printing, without any
// new driver. Rules:
// - Only a session.start carrying the broker's grant (`printProtocol` and the
//   Host's own `printUrl`) does anything. The grant is the administrator's
//   per-user x VM `printers` permission (the RDP one), checked by the broker
//   when the session starts and continuously by the relay; a revocation closes
//   this session's print channel, and the Host then removes its printer.
// - While the channel is open the service (LocalSystem) keeps one printer queue,
//   "Multitap 프린터 (PC)": the in-box "Microsoft Print To PDF" driver (v4,
//   signed, part of Windows) on an in-box "Standard TCP/IP Port" (RAW) pointed
//   at 127.0.0.1:<port>, where this service listens on a fresh loopback port
//   bound with SO_EXCLUSIVEADDRUSE. Nothing is installed: when the driver or the
//   port monitor is missing the capability is simply not advertised.
// - Only the session's Windows user may print to it (printer DACL: that user
//   and their AppContainer apps Print; SYSTEM all; Administrators manage only,
//   no Print; nobody else). A connection to the loopback port is accepted only
//   from the Print Spooler service process (or its PrintIsolationHost), found by
//   the connection's owning process; anything else is closed unread.
// - Each spooler connection is one document (the rendered PDF). It is kept in
//   a delete-on-close file under ProgramData\Multitap\Host\private\print
//   (SYSTEM/Administrators only, links refused, final path verified), at most
//   256 MiB per job and 8 jobs / 512 MiB waiting, then offered to the client in
//   128 KiB chunks with an acknowledgement window and a SHA-256 the relay
//   verifies. A document that cannot be kept is drained (so the VM queue
//   completes) and reported to the client with a fixed reason.
// - print-hold-v1: a channel that only lost its transport, in a session that
//   dials again (channel-resume-v1), leaves the printer, the listener and the
//   documents for up to `printHold`. The next channel gets every document the
//   client did not confirm, from its beginning and under the same id; what is
//   printed meanwhile waits here too. A refusal, the end of the session and
//   the end of that time remove everything as before.
// - The printer and its port are removed when the channel or the session ends,
//   and any left by a crash are removed at the next service start and before
//   the next install (identified by this product's port and exact driver;
//   every other printer, port, driver and setting is untouched). Where the
//   session's user is signed out, their default printer cannot be given back
//   yet: the printer then waits, paused, empty and off its port, until they
//   sign in (PrintLeftoverSweep), because Windows chooses another default for
//   good as soon as a program asks for one that is gone.
// - Diagnostics: hostAction 242 with fixed stage codes and counts only, never a
//   document title, name or content.
#include <winsock2.h>
#include <ws2tcpip.h>
#include "machine.hpp"
#include "operational_log.hpp"
#include "print_default.hpp"
#include "channel_redial.hpp"
#include "broker_route_dial.hpp"
#include "websocket_send.hpp"
#include <winspool.h>
#include <tcpxcv.h>
#include <iphlpapi.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#pragma comment(lib, "winspool.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "cfgmgr32.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "wtsapi32.lib")

namespace host {
inline constexpr const char* printProtocolName = "print-v1";
inline constexpr uint64_t printMaxJobBytes = 256ull * 1024 * 1024;
inline constexpr size_t printMaxQueuedJobs = 8;
inline constexpr uint64_t printMaxQueuedBytes = 512ull * 1024 * 1024;
inline constexpr size_t printMaxTitleUnits = 200;
inline constexpr std::chrono::milliseconds printHold{45000};
// How long a document that was sent to its end is kept without the client's word that it has it all. A dead channel
// is noticed well within a minute. Past ten seconds it gives way when the spooler's next document needs the room.
inline constexpr std::chrono::milliseconds printEndedKeep{60000}, printEndedYield{10000};

// hostAction 242 stages (fixed codes; `expected` carries a count). Not 240,
// which agent.hpp mediaDropped uses.
enum class PrintStage : uint32_t {
  installed = 1, removed = 2, received = 3, delivered = 4, tooLarge = 5, storageFull = 6, peerRejected = 7, cancelled = 8, leftovers = 9,
  driverMissing = 11, nameConflict = 13, listenerFailed = 14, portFailed = 15, printerFailed = 16, securityFailed = 17,
  userUnavailable = 18, storageUnavailable = 19, spoolerUnavailable = 20,
  resultPrinted = 21, resultSaved = 22, resultCancelled = 23, resultFailed = 24, channelClosed = 25, readFailed = 26,
  defaultClaimed = 27, defaultRestored = 28, defaultKept = 29, defaultFailed = 30, defaultRecovered = 31,
  heldResumed = 32, heldOver = 33,  // print-hold-v1: `expected` documents sent again; documents dropped
  queueWaits = 34,                  // the printer waits for its user to sign in
  // The spooler does not answer. `error` 1: the capability report's question (ok: it did after all, `expected` seconds
  // after it was asked); 2: the printer of a stream that ended, which goes when the spooler goes on.
  spoolerSilent = 35 };
// cause: the Windows error behind a failure, when known (default-printer steps).
inline void recordPrintEvent(PrintStage stage, bool ok, uint32_t error = 0, uint32_t count = 0, uint32_t cause = 0) noexcept {
  if (cause) recordHostEvent("hostAction", {{"action", 242}, {"stage", int64_t(stage)}, {"ok", ok ? 1 : 0}, {"error", int64_t(error)}, {"expected", int64_t(count)}, {"cause", int64_t(cause)}});
  else recordHostEvent("hostAction", {{"action", 242}, {"stage", int64_t(stage)}, {"ok", ok ? 1 : 0}, {"error", int64_t(error)}, {"expected", int64_t(count)}});
}
// Recover never returns claimed/restored: those belong to different helper
// operations. An unknown response cannot authorize deleting recovery evidence.
inline bool acceptPrintRecovery(uint32_t code) {
  if (code == uint32_t(DefaultPrinterResult::none)) return true;
  if (code == uint32_t(DefaultPrinterResult::kept) || code == uint32_t(DefaultPrinterResult::recovered)) {
    recordPrintEvent(PrintStage(code), true, code == uint32_t(DefaultPrinterResult::kept) ? printDefaultDetail().reason : 0); return true;
  }
  const bool failed = code == uint32_t(DefaultPrinterResult::failed);
  recordPrintEvent(PrintStage::defaultFailed, false, failed ? printDefaultDetail().reason : uint32_t(DefaultFailure::unexpected), 0, failed ? printDefaultDetail().win32 : 0);
  return false;
}

// The outcome of preparing the printer, sent to the client as print.queue.
enum class PrintSetup { ready, driverUnavailable, spoolerUnavailable, nameConflict, failed };
inline const char* printSetupReason(PrintSetup setup) {
  switch (setup) {
    case PrintSetup::ready: return "";
    case PrintSetup::driverUnavailable: return "print_driver_unavailable";
    case PrintSetup::spoolerUnavailable: return "print_spooler_unavailable";
    case PrintSetup::nameConflict: return "print_name_conflict";
    default: return "print_setup_failed";
  }
}

// The Host's own print channel URL from a granted stream session.start, or "".
inline std::string printSessionUrl(const Json& start, const std::string& sessionId) {
  if (start.get("printProtocol").string() != printProtocolName || start.get("mode").string() != "stream" || sessionId.empty()) return {};
  const auto url = start.get("printUrl").string(), path = "/api/v1/hosts/sessions/" + sessionId + "/print";
  if (url.size() > 512 || !transport::relaySyntax(url,path)) return {};
  return url;
}

// A spooler document name for the client's dialog: control characters removed,
// at most 200 UTF-16 units, never a broken surrogate pair; "" when unusable.
inline std::string printTitle(const std::wstring& document) {
  std::wstring out;
  for (size_t at = 0; at < document.size() && out.size() < printMaxTitleUnits; ++at) {
    const wchar_t unit = document[at];
    if (unit < 32 || unit == 127) continue;
    if (unit >= 0xd800 && unit <= 0xdbff) {
      if (at + 1 < document.size() && document[at + 1] >= 0xdc00 && document[at + 1] <= 0xdfff && out.size() + 2 <= printMaxTitleUnits) { out.push_back(unit); out.push_back(document[++at]); }
      else ++at;  // an unpaired or cut pair is dropped
      continue;
    }
    if (unit >= 0xdc00 && unit <= 0xdfff) continue;
    out.push_back(unit);
  }
  try { return utf8(out); } catch (...) { return {}; }
}

inline bool printSidText(const std::wstring& sid) {
  return sid.size() >= 7 && sid.size() <= 184 && sid.rfind(L"S-1-", 0) == 0 && sid.find_first_not_of(L"S0123456789-") == std::wstring::npos;
}
// The printer's security: the session user (and that user's AppContainer apps,
// which Windows checks together with the user) may print and manage their own
// documents; SYSTEM (the spooler) everything; Administrators manage the queue
// but have no Print right; nobody else has any entry.
// LC=PRINTER_ACCESS_ADMINISTER SW=PRINTER_ACCESS_USE RP/WP=JOB_ACCESS_ADMINISTER/READ.
inline std::wstring printerSecurityDescriptor(const std::wstring& userSid) {
  if (!printSidText(userSid)) throw std::runtime_error("Invalid print user");
  return L"O:SYG:SYD:P(A;;LCSWSDRCWDWO;;;SY)(A;OIIO;RPWPSDRCWDWO;;;SY)(A;;LCSDRCWDWO;;;BA)(A;OIIO;RPWPSDRCWDWO;;;BA)"
         L"(A;;SWRC;;;" + userSid + L")(A;CIIO;GX;;;" + userSid + L")(A;;SWRC;;;AC)(A;CIIO;GX;;;AC)(A;OIIO;RPWPSDRCWDWO;;;CO)";
}
// --- Spooler access (substituted by tests) ---------------------------------
struct PrintPrinterEntry { std::wstring name, port, driver; };
struct PrintSpoolerAccess {
  std::function<bool()> spoolerRunning, driverAvailable, monitorAvailable;
  std::function<std::vector<PrintPrinterEntry>()> printers;  // throws when unreadable
  std::function<std::vector<std::wstring>()> ports;          // throws when unreadable
  std::function<DWORD(const std::wstring& port, uint16_t tcpPort)> addPort;
  std::function<DWORD(const std::wstring& port)> deletePort;
  std::function<DWORD(const std::wstring& name, const std::wstring& port, const std::wstring& sddl)> addPrinter;
  std::function<DWORD(const std::wstring& name)> deletePrinter;
  // A queue that could not be deleted: paused, emptied and moved to the "nul:" port, so that it never
  // stays bound to this session's TCP port after the listener closed.
  // ERROR_SUCCESS once it is off our port. Empty in some tests.
  std::function<DWORD(const std::wstring& name)> quarantinePrinter;
  std::function<void()> retryWait;   // between deletion attempts (production: 200 ms)
  std::function<std::wstring(const std::wstring& name)> printingTitle;
  // Device nodes of our queues the spooler no longer has; empty in tests.
  std::function<uint32_t()> removeStaleDevices;
  // Whether the queue was made for this user (its security says so); nullopt when it names nobody.
  std::function<std::optional<bool>(const std::wstring& name, const std::wstring& userSid)> madeFor;
};

// The one printer queue of a session and its port.
class PrintQueueKeeper {
 public:
  explicit PrintQueueKeeper(PrintSpoolerAccess access) : access_(std::move(access)) {}
  // Printers on this product's ports and unused ports of this product, left by
  // an earlier run. Returns how many were removed. One of our name that `mayGo`
  // refuses waits instead, off its port, and is counted in `waiting`.
  uint32_t removeLeftovers(const std::function<bool(const std::wstring&)>& mayGo = {}, uint32_t* waiting = nullptr) noexcept {
    uint32_t removed = 0;
    try {
      for (const auto& printer : access_.printers()) {
        const bool retired = printQuarantined(printer);
        if (!retired && !printOwnedBinding({printer.port, printer.driver})) continue;
        if (mayGo && (samePrintText(printer.name, printQueueName) || samePrintText(printer.name, printLegacyQueueName)) && !mayGo(printer.name) &&
            (retired || (access_.quarantinePrinter && access_.quarantinePrinter(printer.name) == ERROR_SUCCESS))) { if (waiting) ++*waiting; continue; }
        if (access_.deletePrinter(printer.name) == ERROR_SUCCESS) ++removed;
      }
      const auto printers = access_.printers();
      for (const auto& port : access_.ports()) {
        if (!printOwnedPort(port) || std::any_of(printers.begin(), printers.end(), [&](const auto& printer) { return samePrintText(printer.port, port); })) continue;
        if (access_.deletePort(port) == ERROR_SUCCESS) ++removed;
      }
      if (access_.removeStaleDevices) removed += access_.removeStaleDevices();
    } catch (...) { }
    return removed;
  }
  PrintSetup install(const std::wstring& userSid, uint16_t tcpPort, const std::function<bool()>& recoverDefault = {}) {
    try {
      if (!access_.spoolerRunning()) { recordPrintEvent(PrintStage::spoolerUnavailable, false); return PrintSetup::spoolerUnavailable; }
      if (!access_.driverAvailable() || !access_.monitorAvailable()) { recordPrintEvent(PrintStage::driverMissing, false); return PrintSetup::driverUnavailable; }
      if (!printSidText(userSid) || !tcpPort) return PrintSetup::failed;
      // Preserve the old queue/record if the session user's recovery failed.
      if (recoverDefault && !recoverDefault()) return PrintSetup::failed;
      if (const auto removed = removeLeftovers()) recordPrintEvent(PrintStage::leftovers, true, 0, removed);
      // Any same-name queue not removed as a proven legacy binding is kept.
      for (const auto& printer : access_.printers()) if (samePrintText(printer.name, printQueueName)) { recordPrintEvent(PrintStage::nameConflict, false); return PrintSetup::nameConflict; }
      const auto port = std::wstring(printPortPrefix) + std::to_wstring(tcpPort);
      if (const DWORD error = access_.addPort(port, tcpPort)) { recordPrintEvent(PrintStage::portFailed, false, error); return PrintSetup::failed; }
      port_ = port;
      if (const DWORD error = access_.addPrinter(printQueueName, port_, printerSecurityDescriptor(userSid))) {
        recordPrintEvent(error == ERROR_ACCESS_DENIED ? PrintStage::securityFailed : PrintStage::printerFailed, false, error);
        (void)access_.deletePort(port_); port_.clear(); return PrintSetup::failed;
      }
      recordPrintEvent(PrintStage::installed, true);
      return PrintSetup::ready;
    } catch (...) { remove(); return PrintSetup::failed; }
  }
  // A queue of ours that an earlier removal could not delete, or that waits for its user, on "nul:".
  static bool printQuarantined(const PrintPrinterEntry& printer) { return printRetiredBinding(printer.name, {printer.port, printer.driver}); }
  // Removes this session's printer (its pending documents are purged) and port. A queue that cannot
  // be deleted is tried again, then quarantined (paused, emptied, moved to "nul:"): the listener of
  // this port is about to close, and a queue left on it would send documents to whatever program
  // binds 127.0.0.1:<port> next. The next session's removeLeftovers deletes it.
  // `wait`: the user's default still names this queue and cannot be given back yet; it is quarantined
  // at once. Returns whether one is left for a later look.
  bool remove(bool wait = false) noexcept {
    if (port_.empty()) return false;
    bool ok = true, left = false;
    try {
      for (const auto& printer : access_.printers()) {
        if (!samePrintText(printer.port, port_) || !printOwnedBinding({printer.port, printer.driver})) continue;
        if (wait && access_.quarantinePrinter && access_.quarantinePrinter(printer.name) == ERROR_SUCCESS) { left = true; recordPrintEvent(PrintStage::queueWaits, true); continue; }
        DWORD error = ERROR_GEN_FAILURE;
        for (int attempt = 0; attempt < 3 && error != ERROR_SUCCESS; ++attempt) { error = access_.deletePrinter(printer.name); if (error != ERROR_SUCCESS && attempt < 2 && access_.retryWait) access_.retryWait(); }
        if (error == ERROR_SUCCESS) continue;
        ok = false;
        const DWORD quarantined = access_.quarantinePrinter ? access_.quarantinePrinter(printer.name) : ERROR_NOT_SUPPORTED;
        recordPrintEvent(PrintStage::removed, quarantined == ERROR_SUCCESS, error, 0, quarantined == ERROR_SUCCESS ? 2 : 3);
      }
    } catch (...) { ok = false; }
    try {
      const auto remaining = access_.printers();
      if (std::any_of(remaining.begin(), remaining.end(), [&](const auto& printer) { return samePrintText(printer.port, port_); })) ok = false;
      else ok = access_.deletePort(port_) == ERROR_SUCCESS && ok;
    } catch (...) { ok = false; }
    recordPrintEvent(PrintStage::removed, ok);
    port_.clear();
    return left || !ok;
  }
  bool installed() const { return !port_.empty(); }
  const std::wstring& port() const { return port_; }
 private:
  PrintSpoolerAccess access_;
  std::wstring port_;
};

// --- Windows spooler ---------------------------------------------------------
template <class Enumerate> inline std::vector<BYTE> printEnumeration(Enumerate enumerate, DWORD& count) {
  DWORD needed = 0; count = 0;
  for (int attempt = 0; attempt < 4; ++attempt) {
    std::vector<BYTE> buffer(needed);
    if (enumerate(buffer.empty() ? nullptr : buffer.data(), DWORD(buffer.size()), &needed, &count)) return buffer;
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || !needed || needed > 16 * 1024 * 1024) break;
  }
  throw std::runtime_error("print_enumeration_failed");
}
inline bool printDriverInstalled() {
  try {
    DWORD count = 0;
    const auto buffer = printEnumeration([](BYTE* data, DWORD size, DWORD* needed, DWORD* found) { return EnumPrinterDriversW(nullptr, nullptr, 1, data, size, needed, found); }, count);
    const auto* drivers = reinterpret_cast<const DRIVER_INFO_1W*>(buffer.data());
    for (DWORD i = 0; i < count; ++i) if (drivers[i].pName && samePrintText(drivers[i].pName, printDriverName)) return true;
  } catch (...) { }
  return false;
}
inline bool printMonitorInstalled() {
  try {
    DWORD count = 0;
    const auto buffer = printEnumeration([](BYTE* data, DWORD size, DWORD* needed, DWORD* found) { return EnumMonitorsW(nullptr, 1, data, size, needed, found); }, count);
    const auto* monitors = reinterpret_cast<const MONITOR_INFO_1W*>(buffer.data());
    for (DWORD i = 0; i < count; ++i) if (monitors[i].pName && samePrintText(monitors[i].pName, printMonitorName)) return true;
  } catch (...) { }
  return false;
}
inline std::vector<PrintPrinterEntry> printLocalPrinters() {
  DWORD count = 0;
  const auto buffer = printEnumeration([](BYTE* data, DWORD size, DWORD* needed, DWORD* found) { return EnumPrintersW(PRINTER_ENUM_LOCAL, nullptr, 2, data, size, needed, found); }, count);
  const auto* printers = reinterpret_cast<const PRINTER_INFO_2W*>(buffer.data());
  std::vector<PrintPrinterEntry> out;
  for (DWORD i = 0; i < count; ++i) if (printers[i].pPrinterName) out.push_back({printers[i].pPrinterName, printers[i].pPortName ? printers[i].pPortName : L"", !(printers[i].Attributes & PRINTER_ATTRIBUTE_NETWORK) && printers[i].pDriverName ? printers[i].pDriverName : L""});
  return out;
}
inline std::vector<std::wstring> printLocalPorts() {
  DWORD count = 0;
  const auto buffer = printEnumeration([](BYTE* data, DWORD size, DWORD* needed, DWORD* found) { return EnumPortsW(nullptr, 1, data, size, needed, found); }, count);
  const auto* ports = reinterpret_cast<const PORT_INFO_1W*>(buffer.data());
  std::vector<std::wstring> out;
  for (DWORD i = 0; i < count; ++i) if (ports[i].pName) out.emplace_back(ports[i].pName);
  return out;
}
inline DWORD printTcpPortCommand(const wchar_t* command, const BYTE* data, DWORD size) {
  wchar_t monitor[] = L",XcvMonitor Standard TCP/IP Port";
  PRINTER_DEFAULTSW defaults{nullptr, nullptr, SERVER_ACCESS_ADMINISTER}; HANDLE xcv = nullptr;
  if (!OpenPrinterW(monitor, &xcv, &defaults)) return GetLastError();
  DWORD needed = 0, status = ERROR_SUCCESS;
  const BOOL called = XcvDataW(xcv, command, const_cast<BYTE*>(data), size, nullptr, 0, &needed, &status);
  const DWORD error = called ? status : GetLastError();
  ClosePrinter(xcv); return error;
}
// A RAW (9100-style) port to 127.0.0.1:tcpPort without SNMP.
inline DWORD printAddTcpPort(const std::wstring& name, uint16_t tcpPort) {
  if (name.empty() || name.size() >= MAX_PORTNAME_LEN) return ERROR_INVALID_PARAMETER;
  PORT_DATA_1 data{};
  wcsncpy_s(data.sztPortName, name.c_str(), _TRUNCATE); wcscpy_s(data.sztHostAddress, L"127.0.0.1"); wcscpy_s(data.sztIPAddress, L"127.0.0.1");
  data.dwVersion = 1; data.dwProtocol = PROTOCOL_RAWTCP_TYPE; data.cbSize = sizeof(data); data.dwPortNumber = tcpPort; data.dwSNMPEnabled = 0; data.dwDoubleSpool = 0;
  return printTcpPortCommand(L"AddPort", reinterpret_cast<const BYTE*>(&data), sizeof(data));
}
inline DWORD printDeleteTcpPort(const std::wstring& name) {
  if (name.empty() || name.size() >= MAX_PORTNAME_LEN) return ERROR_INVALID_PARAMETER;
  DELETE_PORT_DATA_1 data{}; wcsncpy_s(data.psztPortName, name.c_str(), _TRUNCATE); data.dwVersion = 1;
  const DWORD error = printTcpPortCommand(L"DeletePort", reinterpret_cast<const BYTE*>(&data), sizeof(data));
  return error == ERROR_UNKNOWN_PORT ? ERROR_SUCCESS : error;
}
// True when every entry granting Print belongs to SYSTEM, [user] or ALL
// APPLICATION PACKAGES (checked after creation: the queue must never be
// usable by another account, even for a moment after a refused descriptor).
inline bool printQueueSecured(HANDLE printer, const std::wstring& userSid) {
  DWORD needed = 0; GetPrinterW(printer, 3, nullptr, 0, &needed);
  if (!needed || needed > 1024 * 1024) return false;
  std::vector<BYTE> buffer(needed);
  if (!GetPrinterW(printer, 3, buffer.data(), needed, &needed)) return false;
  const auto* info = reinterpret_cast<const PRINTER_INFO_3*>(buffer.data());
  PACL dacl = nullptr; BOOL present = FALSE, defaulted = FALSE;
  if (!info->pSecurityDescriptor || !GetSecurityDescriptorDacl(info->pSecurityDescriptor, &present, &dacl, &defaulted) || !present || !dacl) return false;
  PSID user = nullptr, packages = nullptr;
  if (!ConvertStringSidToSidW(userSid.c_str(), &user)) return false;
  struct FreeSid { PSID& value; ~FreeSid() { if (value) LocalFree(value); } } freeUser{user}, freePackages{packages};
  if (!ConvertStringSidToSidW(L"S-1-15-2-1", &packages)) return false;
  bool userCanPrint = false;
  for (DWORD i = 0; i < dacl->AceCount; ++i) {
    void* raw = nullptr; if (!GetAce(dacl, i, &raw)) return false;
    const auto* header = static_cast<const ACE_HEADER*>(raw);
    if (header->AceType == ACCESS_DENIED_ACE_TYPE) continue;
    if (header->AceType != ACCESS_ALLOWED_ACE_TYPE) return false;
    const auto* ace = static_cast<const ACCESS_ALLOWED_ACE*>(raw);
    if (header->AceFlags & INHERIT_ONLY_ACE) continue;
    if (!(ace->Mask & (PRINTER_ACCESS_USE | GENERIC_ALL | GENERIC_EXECUTE))) continue;
    PSID sid = const_cast<DWORD*>(&ace->SidStart);
    if (EqualSid(sid, user)) { userCanPrint = true; continue; }
    if (IsWellKnownSid(sid, WinLocalSystemSid) || EqualSid(sid, packages)) continue;
    return false;
  }
  return userCanPrint;
}
inline DWORD printAddQueue(const std::wstring& name, const std::wstring& port, const std::wstring& sddl) {
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr)) return GetLastError();
  struct FreeDescriptor { PSECURITY_DESCRIPTOR value; ~FreeDescriptor() { LocalFree(value); } } freeDescriptor{descriptor};
  const auto userStart = sddl.find(L"(A;;SWRC;;;") + 11, userEnd = sddl.find(L')', userStart);
  const auto userSid = sddl.substr(userStart, userEnd - userStart);
  std::wstring printerName = name, portName = port, driver = printDriverName, processor = L"winprint", datatype = L"RAW",
      // Settings > Printers shows it to the session's person: their language (the service is SYSTEM).
      comment = ui_text::get(ui_text::Id::PrinterComment, multitap::ui::sidLanguage(userSid));
  PRINTER_INFO_2W info{};
  info.pPrinterName = printerName.data(); info.pPortName = portName.data(); info.pDriverName = driver.data(); info.pPrintProcessor = processor.data();
  info.pDatatype = datatype.data(); info.pComment = comment.data(); info.pSecurityDescriptor = descriptor;
  info.Attributes = PRINTER_ATTRIBUTE_LOCAL | PRINTER_ATTRIBUTE_QUEUED; info.Priority = 1; info.DefaultPriority = 1;
  HANDLE printer = AddPrinterW(nullptr, 2, reinterpret_cast<LPBYTE>(&info));
  if (!printer) return GetLastError();
  bool secured = printQueueSecured(printer, userSid);
  if (!secured) {
    PRINTER_INFO_3 security{descriptor};
    secured = SetPrinterW(printer, 3, reinterpret_cast<LPBYTE>(&security), 0) && printQueueSecured(printer, userSid);
  }
  if (!secured) { SetPrinterW(printer, 0, nullptr, PRINTER_CONTROL_PURGE); DeletePrinter(printer); ClosePrinter(printer); return ERROR_ACCESS_DENIED; }
  ClosePrinter(printer); return ERROR_SUCCESS;
}
inline DWORD printDeleteQueue(const std::wstring& name) {
  std::wstring copy = name; PRINTER_DEFAULTSW defaults{nullptr, nullptr, PRINTER_ALL_ACCESS}; HANDLE printer = nullptr;
  if (!OpenPrinterW(copy.data(), &printer, &defaults)) { const DWORD error = GetLastError(); return error == ERROR_INVALID_PRINTER_NAME ? ERROR_SUCCESS : error; }
  SetPrinterW(printer, 0, nullptr, PRINTER_CONTROL_PURGE);
  const DWORD error = DeletePrinter(printer) ? ERROR_SUCCESS : GetLastError();
  ClosePrinter(printer); return error;
}
// A queue that could not be deleted: paused and emptied first (nothing is sent anywhere any more), then
// moved to the "nul:" port. ERROR_SUCCESS only when it is no longer on its TCP port.
inline DWORD printQuarantineQueue(const std::wstring& name) {
  std::wstring copy = name; PRINTER_DEFAULTSW defaults{nullptr, nullptr, PRINTER_ALL_ACCESS}; HANDLE printer = nullptr;
  if (!OpenPrinterW(copy.data(), &printer, &defaults)) return GetLastError();
  SetPrinterW(printer, 0, nullptr, PRINTER_CONTROL_PAUSE);
  SetPrinterW(printer, 0, nullptr, PRINTER_CONTROL_PURGE);
  DWORD error = ERROR_GEN_FAILURE, needed = 0;
  GetPrinterW(printer, 5, nullptr, 0, &needed);
  if (needed && needed < 65536) {
    std::vector<BYTE> buffer(needed);
    if (GetPrinterW(printer, 5, buffer.data(), needed, &needed)) {
      auto* info = reinterpret_cast<PRINTER_INFO_5W*>(buffer.data());
      std::wstring nul = L"nul:"; info->pPortName = nul.data();
      error = SetPrinterW(printer, 5, buffer.data(), 0) ? ERROR_SUCCESS : GetLastError();
    } else error = GetLastError();
  }
  ClosePrinter(printer); return error;
}
// The document the spooler is sending now (queued printing: one at a time).
inline std::wstring printCurrentDocument(const std::wstring& name) {
  std::wstring copy = name; PRINTER_DEFAULTSW defaults{nullptr, nullptr, PRINTER_ACCESS_USE}; HANDLE printer = nullptr;
  if (!OpenPrinterW(copy.data(), &printer, &defaults)) return {};
  std::wstring title;
  try {
    DWORD count = 0;
    const auto buffer = printEnumeration([printer](BYTE* data, DWORD size, DWORD* needed, DWORD* found) { return EnumJobsW(printer, 0, 64, 1, data, size, needed, found); }, count);
    const auto* jobs = reinterpret_cast<const JOB_INFO_1W*>(buffer.data());
    for (DWORD i = 0; i < count; ++i) if ((jobs[i].Status & JOB_STATUS_PRINTING) && jobs[i].pDocument) { title = jobs[i].pDocument; break; }
  } catch (...) { }
  ClosePrinter(printer); return title;
}
// Windows keeps a PnP node (SWD\PRINTENUM\{GUID}, class PrintQueue) for each
// queue; a deleted queue's node can stay behind as a non-present device, and
// Settings > Printers lists it as one more "Multitap 프린터 (PC)" that is
// "연결되어 있지 않음" (in a field case two next to the live queue, one per
// earlier session). Removed only when the node is not present, enumerated by
// PRINTENUM, of class PrintQueue and named exactly like our queue; a live
// queue's node and every other device stay untouched. Returns how many went.
inline uint32_t printRemoveStaleQueueDevices() noexcept {
  static const GUID printQueueClass{0x1ed2bbf9, 0x11f0, 0x4084, {0xb2, 0x1f, 0xad, 0x83, 0xa8, 0xe6, 0xdc, 0xdc}};
  std::vector<std::wstring> stale;
  if (const HDEVINFO set = SetupDiGetClassDevsW(&printQueueClass, nullptr, nullptr, 0); set != INVALID_HANDLE_VALUE) {
    SP_DEVINFO_DATA info{sizeof(info)};
    for (DWORD i = 0; i < 4096 && SetupDiEnumDeviceInfo(set, i, &info); ++i) {
      wchar_t id[MAX_DEVICE_ID_LEN]{};
      if (CM_Get_Device_IDW(info.DevInst, id, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS || _wcsnicmp(id, L"SWD\\PRINTENUM\\{", 15) != 0) continue;
      DEVINST live = 0;
      if (CM_Locate_DevNodeW(&live, id, CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS) continue;  // present: a live queue
      wchar_t name[256]{}; DWORD type = 0;
      if (!SetupDiGetDeviceRegistryPropertyW(set, &info, SPDRP_FRIENDLYNAME, &type, reinterpret_cast<BYTE*>(name), sizeof(name) - sizeof(wchar_t), nullptr) || type != REG_SZ) continue;
      if (printQueueName == name || printLegacyQueueName == name) stale.emplace_back(id);  // also ghosts of the previous label
    }
    SetupDiDestroyDeviceInfoList(set);
  }
  uint32_t removed = 0;
  for (const auto& id : stale) {
    const HDEVINFO one = SetupDiCreateDeviceInfoList(&printQueueClass, nullptr);
    if (one == INVALID_HANDLE_VALUE) continue;
    SP_DEVINFO_DATA info{sizeof(info)};
    if (SetupDiOpenDeviceInfoW(one, id.c_str(), nullptr, 0, &info) && SetupDiCallClassInstaller(DIF_REMOVE, one, &info)) ++removed;
    SetupDiDestroyDeviceInfoList(one);
  }
  return removed;
}
// The accounts that may print by this list (printerSecurityDescriptor): this one, another one, or none.
inline std::optional<bool> printMadeFor(PACL dacl, const std::wstring& userSid) {
  std::optional<bool> made;
  for (DWORD i = 0; dacl && i < dacl->AceCount; ++i) {
    void* raw = nullptr; if (!GetAce(dacl, i, &raw)) return std::nullopt;
    const auto* ace = static_cast<const ACCESS_ALLOWED_ACE*>(raw);
    if (ace->Header.AceType != ACCESS_ALLOWED_ACE_TYPE || (ace->Header.AceFlags & INHERIT_ONLY_ACE) || !(ace->Mask & (PRINTER_ACCESS_USE | GENERIC_ALL | GENERIC_EXECUTE))) continue;
    LPWSTR text = nullptr; if (!ConvertSidToStringSidW(const_cast<DWORD*>(&ace->SidStart), &text)) continue;
    const std::wstring sid(text); LocalFree(text);
    if (sid == userSid) return true;
    if (sid.rfind(L"S-1-5-21-", 0) == 0 || sid.rfind(L"S-1-12-1-", 0) == 0) made = false;  // Windows and domain accounts, Entra accounts
  }
  return made;
}
inline std::optional<bool> printQueueMadeFor(const std::wstring& name, const std::wstring& userSid) {
  std::wstring copy = name; PRINTER_DEFAULTSW defaults{nullptr, nullptr, PRINTER_ACCESS_USE | READ_CONTROL}; HANDLE printer = nullptr;
  if (!OpenPrinterW(copy.data(), &printer, &defaults)) return std::nullopt;
  struct Close { HANDLE value; ~Close() { ClosePrinter(value); } } close{printer};
  DWORD needed = 0; GetPrinterW(printer, 3, nullptr, 0, &needed);
  if (!needed || needed > 1024 * 1024) return std::nullopt;
  std::vector<BYTE> buffer(needed);
  if (!GetPrinterW(printer, 3, buffer.data(), needed, &needed)) return std::nullopt;
  PACL dacl = nullptr; BOOL present = FALSE, defaulted = FALSE;
  const auto* info = reinterpret_cast<const PRINTER_INFO_3*>(buffer.data());
  if (!info->pSecurityDescriptor || !GetSecurityDescriptorDacl(info->pSecurityDescriptor, &present, &dacl, &defaulted) || !present) return std::nullopt;
  return printMadeFor(dacl, userSid);
}
inline PrintSpoolerAccess nativePrintSpoolerAccess() {
  PrintSpoolerAccess access;
  access.spoolerRunning = [] { return printSpoolerProcessId() != 0; };
  access.driverAvailable = printDriverInstalled; access.monitorAvailable = printMonitorInstalled;
  access.printers = printLocalPrinters; access.ports = printLocalPorts;
  access.addPort = printAddTcpPort; access.deletePort = printDeleteTcpPort;
  access.addPrinter = printAddQueue; access.deletePrinter = printDeleteQueue;
  access.quarantinePrinter = printQuarantineQueue; access.retryWait = [] { Sleep(200); };
  access.printingTitle = printCurrentDocument;
  access.removeStaleDevices = printRemoveStaleQueueDevices; access.madeFor = printQueueMadeFor;
  return access;
}
// Advertised only when nothing would have to be installed (checked at most
// once a minute; the spooler can be stopped or the optional feature removed).
// Why printing is not offered ("" when it is): the spooler is not running, or the
// driver / port monitor the printer needs is missing. A client whose account may
// print says so instead of silently having no printer.
inline const char* printUnavailableReason(bool spooler, bool driver, bool monitor) {
  return !spooler ? "print_spooler_unavailable" : (!driver || !monitor) ? "print_driver_unavailable" : "";
}
// Set when Host settings changed something printing depends on (the spooler):
// the next read observes again instead of answering from the cache.
inline std::atomic<bool>& printRedirectionRecheck() { static std::atomic<bool> value{false}; return value; }
// The capability report's print check: the spooler's SCM status (five SCM
// calls) and its drivers and port monitors (two enumerations of two spooler
// calls each). It ran every minute. A result is now kept while the spooler
// process it found keeps running (a handle checked without waiting), at most
// ten minutes while printing is offered (a removed driver or port monitor);
// one minute while it is not, or when the spooler cannot be watched.
// The spooler is asked on a thread of its own: its calls have no limit, and one
// that hangs holds whoever asks it. The report is built on the only thread that
// sends on the Host's channel. Held there, no report went out while the channel
// itself looked alive, and the Broker refused every connection to the desktop.
// A report waits `answerWait` at most for a question it has just asked (an
// ordinary spooler answers in milliseconds); otherwise it says what was last
// known, and nothing about printing as long as nothing is known.
struct PrintCheckAccess {
  std::function<DWORD()> spooler;        // the running spooler's PID, 0 when it is not running
  std::function<HANDLE(DWORD)> watch;    // signalled when that process ends; nullptr when it cannot be opened
  std::function<bool()> driver, monitor;
};
class PrintAvailability {
 public:
  static constexpr uint64_t offeredMaxAgeMs = 600000, unofferedMaxAgeMs = 60000;
  static constexpr std::chrono::milliseconds answerWait{1000};
  // As printUnavailableReason; nullptr: not known yet.
  const char* reason(uint64_t now, const PrintCheckAccess& access, bool recheck) {
    State& state = *state_; std::unique_lock lock(state.mutex);
    state.recheck = state.recheck || recheck;
    const bool ended = state.spooler.value && WaitForSingleObject(state.spooler.value, 0) != WAIT_TIMEOUT;
    const uint64_t maxAge = state.reason && !*state.reason && state.spooler.value ? offeredMaxAgeMs : unofferedMaxAgeMs;
    if (!state.asking && (state.recheck || ended || !state.checked || now < state.at || now - state.at >= maxAge)) {
      std::thread([shared = state_, access] { ask(*shared, access); }).detach();
      state.asking = state.checked = true; state.recheck = false; state.at = now; state.until = std::chrono::steady_clock::now() + answerWait;
    }
    const bool answered = state.answered.wait_until(lock, state.until, [&] { return !state.asking; });
    const bool silent = !answered && !std::exchange(state.silent, true); const char* known = state.reason;
    lock.unlock();
    if (silent) recordPrintEvent(PrintStage::spoolerSilent, false, 1);
    return known;
  }
 private:
  // Shared with the thread that asks: it may still wait when the last report has gone out.
  struct State {
    std::mutex mutex; std::condition_variable answered; WinHandle spooler; std::chrono::steady_clock::time_point until{};
    bool asking = false, checked = false, recheck = false, silent = false; uint64_t at = 0; const char* reason = nullptr;
  };
  std::shared_ptr<State> state_ = std::make_shared<State>();
  static void ask(State& state, const PrintCheckAccess& access) noexcept {
    const auto began = std::chrono::steady_clock::now(); const char* reason = nullptr; WinHandle spooler; bool silent = false;
    try {
      const DWORD pid = access.spooler(); spooler = WinHandle(pid ? access.watch(pid) : nullptr);
      reason = printUnavailableReason(pid != 0, pid && access.driver(), pid && access.monitor());
      // Its process ended under the question (a spooler that hung is ended and started again): that is no answer about
      // the one that runs now.
      if (spooler.value && WaitForSingleObject(spooler.value, 0) != WAIT_TIMEOUT) reason = nullptr;
    } catch (...) { reason = nullptr; }
    {
      std::lock_guard lock(state.mutex);
      if (reason) { state.reason = reason; state.spooler = std::move(spooler); } else state.checked = false;  // the next report asks again
      state.asking = false; silent = std::exchange(state.silent, false);
    }
    state.answered.notify_all();
    if (silent) recordPrintEvent(PrintStage::spoolerSilent, true, 1, uint32_t(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - began).count()));
  }
};
inline const char* printRedirectionState() {
  static PrintAvailability availability;
  static const PrintCheckAccess access{printSpoolerProcessId, [](DWORD pid) { return OpenProcess(SYNCHRONIZE, FALSE, pid); }, printDriverInstalled, printMonitorInstalled};
  return availability.reason(GetTickCount64(), access, printRedirectionRecheck().exchange(false));
}
inline bool printRedirectionAvailable() { const char* reason = printRedirectionState(); return reason && !*reason; }
inline std::string printCapabilityFields(const char* reason) {
  if (!reason) return {};
  return *reason ? std::string(",\"printUnavailableReason\":\"") + reason + '"' : std::string(",\"printProtocol\":\"") + printProtocolName + '"';
}
inline std::string printCapabilityFields() { return printCapabilityFields(printRedirectionState()); }

// The session's Windows user (the identity allowed to print to the queue).
inline std::optional<std::wstring> printSessionUserSid(DWORD session) {
  HANDLE raw = nullptr;
  if (session == 0 || session == 0xffffffff || !WTSQueryUserToken(session, &raw)) return std::nullopt;
  WinHandle token(raw); DWORD size = 0; GetTokenInformation(token.value, TokenUser, nullptr, 0, &size);
  if (!size || size > 65536) return std::nullopt;
  std::vector<BYTE> data(size);
  if (!GetTokenInformation(token.value, TokenUser, data.data(), size, &size)) return std::nullopt;
  const auto sid = reinterpret_cast<TOKEN_USER*>(data.data())->User.Sid;
  if (!IsValidSid(sid) || IsWellKnownSid(sid, WinLocalSystemSid)) return std::nullopt;
  LPWSTR text = nullptr; if (!ConvertSidToStringSidW(sid, &text)) return std::nullopt;
  std::wstring value(text); LocalFree(text);
  return printSidText(value) ? std::optional(value) : std::nullopt;
}
// The process that owns the other end of an accepted loopback connection.
inline DWORD printLoopbackPeerProcess(SOCKET socket) {
  sockaddr_in peer{}, local{}; int peerSize = sizeof(peer), localSize = sizeof(local);
  if (getpeername(socket, reinterpret_cast<sockaddr*>(&peer), &peerSize) || getsockname(socket, reinterpret_cast<sockaddr*>(&local), &localSize)) return 0;
  if (peer.sin_family != AF_INET || peer.sin_addr.s_addr != htonl(INADDR_LOOPBACK)) return 0;
  DWORD size = 0; std::vector<BYTE> data;
  for (int attempt = 0; attempt < 4; ++attempt) {
    const DWORD result = GetExtendedTcpTable(data.empty() ? nullptr : data.data(), &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_CONNECTIONS, 0);
    if (result == NO_ERROR && !data.empty()) break;
    if ((result != ERROR_INSUFFICIENT_BUFFER && result != NO_ERROR) || !size || size > 16 * 1024 * 1024) return 0;
    data.assign(size + 4096, 0); size = DWORD(data.size());
  }
  if (data.empty()) return 0;
  const auto* table = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(data.data());
  for (DWORD i = 0; i < table->dwNumEntries; ++i) {
    const auto& row = table->table[i];
    if (row.dwLocalAddr == peer.sin_addr.s_addr && u_short(row.dwLocalPort) == peer.sin_port &&
        row.dwRemoteAddr == local.sin_addr.s_addr && u_short(row.dwRemotePort) == local.sin_port) return row.dwOwningPid;
  }
  return 0;
}
// The Print Spooler service process, or its driver isolation host (System32,
// session 0). A user process cannot be either.
inline bool printTrustedSpooler(DWORD pid) {
  if (!pid) return false;
  if (pid == printSpoolerProcessId()) return true;
  DWORD session = 1; if (!ProcessIdToSessionId(pid, &session) || session != 0) return false;
  WinHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)); if (!process.value) return false;
  std::wstring path(1024, L'\0'); DWORD length = DWORD(path.size());
  if (!QueryFullProcessImageNameW(process.value, 0, path.data(), &length)) return false;
  path.resize(length);
  wchar_t system[MAX_PATH]{}; const UINT systemLength = GetSystemDirectoryW(system, MAX_PATH);
  if (!systemLength || systemLength >= MAX_PATH) return false;
  return samePrintText(path, std::wstring(system) + L"\\PrintIsolationHost.exe");
}

// --- Job storage -------------------------------------------------------------
class PrintDigest {
 public:
  PrintDigest() {
    if (BCryptOpenAlgorithmProvider(&algorithm_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) throw std::runtime_error("print_digest_unavailable");
    DWORD size = 0, got = 0;
    if (BCryptGetProperty(algorithm_, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&size), sizeof(size), &got, 0) < 0) { close(); throw std::runtime_error("print_digest_unavailable"); }
    object_.resize(size);
    if (BCryptCreateHash(algorithm_, &hash_, object_.data(), size, nullptr, 0, 0) < 0) { close(); throw std::runtime_error("print_digest_unavailable"); }
  }
  ~PrintDigest() { close(); }
  PrintDigest(const PrintDigest&) = delete; PrintDigest& operator=(const PrintDigest&) = delete;
  void update(const uint8_t* data, size_t size) { if (size && BCryptHashData(hash_, const_cast<PUCHAR>(data), ULONG(size), 0) < 0) throw std::runtime_error("print_digest_failed"); }
  std::string finish() {
    std::array<uint8_t, 32> digest{};
    if (BCryptFinishHash(hash_, digest.data(), ULONG(digest.size()), 0) < 0) throw std::runtime_error("print_digest_failed");
    const char hex[] = "0123456789abcdef"; std::string out;
    for (const auto value : digest) { out += hex[value >> 4]; out += hex[value & 15]; }
    return out;
  }
 private:
  BCRYPT_ALG_HANDLE algorithm_ = nullptr; BCRYPT_HASH_HANDLE hash_ = nullptr; std::vector<uint8_t> object_;
  void close() { if (hash_) BCryptDestroyHash(hash_); hash_ = nullptr; if (algorithm_) BCryptCloseAlgorithmProvider(algorithm_, 0); algorithm_ = nullptr; }
};
inline std::string printBase64(const uint8_t* data, size_t size) {
  DWORD length = 0;
  if (!CryptBinaryToStringA(data, DWORD(size), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &length)) throw std::runtime_error("print_base64_failed");
  std::string out(length, '\0');
  if (!CryptBinaryToStringA(data, DWORD(size), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, out.data(), &length)) throw std::runtime_error("print_base64_failed");
  out.resize(length); return out;
}
inline std::wstring printFinalPath(HANDLE handle) {
  std::wstring buffer(512, L'\0');
  for (int attempt = 0; attempt < 4; ++attempt) {
    const DWORD length = GetFinalPathNameByHandleW(handle, buffer.data(), DWORD(buffer.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!length) return {};
    if (length < buffer.size()) { buffer.resize(length); return buffer; }
    buffer.resize(size_t(length) + 1);
  }
  return {};
}
inline std::filesystem::path printJobDirectory() { return machineDirectory() / L"private" / L"print"; }
// Waiting jobs, shared with the listener (which only accepts with room left).
struct PrintBudget {
  std::atomic<uint32_t> jobs{0}; std::atomic<uint64_t> bytes{0};
  bool room() const { return jobs.load() < printMaxQueuedJobs && bytes.load() < printMaxQueuedBytes; }
};
// One document: a delete-on-close file in the protected folder, written while
// the spooler sends it and read while it goes to the client. Windows deletes it
// when the last handle closes, including when this process ends abnormally.
class PrintJobFile {
 public:
  PrintJobFile(WinHandle file, std::shared_ptr<PrintBudget> budget) : file_(std::move(file)), budget_(std::move(budget)) { if (budget_) budget_->jobs++; }
  ~PrintJobFile() { if (budget_) { budget_->jobs--; budget_->bytes -= size_; } }
  PrintJobFile(const PrintJobFile&) = delete; PrintJobFile& operator=(const PrintJobFile&) = delete;
  bool append(const uint8_t* data, size_t size) {
    DWORD written = 0;
    if (!size) return true;
    if (!WriteFile(file_.value, data, DWORD(size), &written, nullptr) || written != size) return false;
    digest_.update(data, size); size_ += size; if (budget_) budget_->bytes += size;
    return true;
  }
  bool read(uint64_t offset, uint8_t* out, size_t size) const {
    if (offset > size_ || size > size_ - offset) return false;
    OVERLAPPED at{}; at.Offset = DWORD(offset); at.OffsetHigh = DWORD(offset >> 32); DWORD read = 0;
    return ReadFile(file_.value, out, DWORD(size), &read, &at) && read == size;
  }
  std::string finish() { return digest_.finish(); }
  uint64_t size() const { return size_; }
 private:
  WinHandle file_; std::shared_ptr<PrintBudget> budget_; PrintDigest digest_; uint64_t size_ = 0;
};
// The protected folder, opened as itself and held for the session (never a link,
// owned and writable only by SYSTEM/Administrators unless a test opts out).
class PrintJobStore {
 public:
  PrintJobStore(std::filesystem::path directory, std::shared_ptr<PrintBudget> budget, bool secure = true) : directory_(std::move(directory)), budget_(std::move(budget)) {
    if (!directory_.is_absolute() || !directory_.has_relative_path() || !directory_.has_filename()) throw std::runtime_error("print_storage_untrusted");
    if (secure) prepareMachineDirectory();
    // Every folder from the drive root down is opened as itself, refused when
    // it is a junction or symbolic link, and held without delete sharing, so the
    // final path below is where the documents really are. The parents are
    // checked before the documents' folder is created in them.
    auto current = directory_.root_path();
    const auto hold = [&](const std::filesystem::path& folderPath) {
      WinHandle folder(CreateFileW(folderPath.c_str(), FILE_READ_ATTRIBUTES | READ_CONTROL | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
      FILE_ATTRIBUTE_TAG_INFO info{};
      if (folder.value == INVALID_HANDLE_VALUE || !GetFileInformationByHandleEx(folder.value, FileAttributeTagInfo, &info, sizeof(info)) ||
          !(info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) throw std::runtime_error("print_storage_untrusted");
      folders_.push_back(std::move(folder));
    };
    for (const auto& part : directory_.parent_path().relative_path()) {
      if (part.empty() || part == L"." || part == L"..") throw std::runtime_error("print_storage_untrusted");
      current /= part; hold(current);
    }
    if (secure) secureDirectory(directory_, false);
    else if (!CreateDirectoryW(directory_.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) throw std::runtime_error("print_storage_unavailable");
    hold(directory_);
    if (secure && !trustedMachineFile(directory_)) throw std::runtime_error("print_storage_untrusted");
    final_ = printFinalPath(folders_.back().value);
    if (final_.empty()) throw std::runtime_error("print_storage_untrusted");
  }
  // A fresh document file, or nullptr when none can be made safely.
  std::shared_ptr<PrintJobFile> create() const {
    try {
      const auto name = L"job-" + randomName() + L".pdf";
      WinHandle file(CreateFileW((directory_ / name).c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
          FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
      if (file.value == INVALID_HANDLE_VALUE) return nullptr;
      if (!samePrintText(printFinalPath(file.value), final_ + L"\\" + name)) return nullptr;
      return std::make_shared<PrintJobFile>(std::move(file), budget_);
    } catch (...) { return nullptr; }
  }
  // Documents left by a power loss (delete-on-close never ran): regular files
  // named job-<32 hex>.pdf only.
  static uint32_t sweep(const std::filesystem::path& directory, bool requireTrusted = true) noexcept {
    uint32_t removed = 0;
    try {
      const DWORD attributes = GetFileAttributesW(directory.c_str());
      if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY) || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) || (requireTrusted && !trustedMachineFile(directory))) return 0;
      size_t seen = 0;
      for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        if (++seen > 4096) break;
        const auto name = entry.path().filename().wstring();
        if (name.size() != 40 || name.rfind(L"job-", 0) != 0 || name.substr(36) != L".pdf" || name.substr(4, 32).find_first_not_of(L"0123456789abcdef") != std::wstring::npos) continue;
        WinHandle file(CreateFileW(entry.path().c_str(), DELETE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        FILE_ATTRIBUTE_TAG_INFO info{}; FILE_DISPOSITION_INFO disposition{TRUE};
        if (file.value != INVALID_HANDLE_VALUE && GetFileInformationByHandleEx(file.value, FileAttributeTagInfo, &info, sizeof(info)) &&
            !(info.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
            SetFileInformationByHandle(file.value, FileDispositionInfo, &disposition, sizeof(disposition))) ++removed;
      }
    } catch (...) { }
    return removed;
  }
 private:
  std::filesystem::path directory_; std::shared_ptr<PrintBudget> budget_; std::vector<WinHandle> folders_; std::wstring final_;
};

// One document ready for the client.
struct PrintJob {
  std::string id, sha256, title; uint64_t size = 0;
  std::function<bool(uint64_t offset, uint8_t* out, size_t size)> read;
  std::shared_ptr<void> owner;  // keeps the file (and its budget share) alive
  bool announced = false;       // the client heard of it
  uint32_t losses = 0;          // channels that were lost while it was on its way
};
inline constexpr uint32_t printMaxLosses = 5;

// --- Session logic (no transport, no spooler: tests drive it directly) --------
// Relay messages in, print.* messages out. One document is offered at a time:
// header, chunks while the client's acknowledgements leave room in the window,
// then the end with its SHA-256.
class PrintSessionCore {
 public:
  // false: the message could not be queued now (retried by pump()).
  using Send = std::function<bool(const std::string&)>;
  struct Hooks { std::function<PrintSetup()> install; std::function<void()> remove; std::function<bool()> full = {}; };  // full: no room for the next document
  PrintSessionCore(std::string sessionId, Send send, Hooks hooks) : sessionId_(std::move(sessionId)), send_(std::move(send)), hooks_(std::move(hooks)) {}
  ~PrintSessionCore() { closed(); }
  // A relay message. false: the channel must close.
  bool message(const Json& value) {
    const auto type = value.get("type").string();
    if (type == "print.error" || type == "print.channel.closed") return false;
    if (type == "print.ready") {
      if (ready_ || value.get("sessionId").string() != sessionId_ || value.get("protocol").string() != printProtocolName) return false;
      const auto& limits = value.get("limits");
      const auto integer = [](double number, double low, double high) { return std::isfinite(number) && std::floor(number) == number && number >= low && number <= high; };
      const double chunk = limits.get("chunkBytes").number(-1), window = limits.get("windowChunks").number(-1), maximum = limits.get("maxJobBytes").number(-1);
      if (!integer(chunk, 1024, 131072) || !integer(window, 1, 64) || !integer(maximum, 1, 1ull << 40)) return false;
      chunkBytes_ = size_t(chunk); windowChunks_ = size_t(window); maxJobBytes_ = std::min<uint64_t>(uint64_t(maximum), printMaxJobBytes); ready_ = true;
      // Held over a lost channel (detach()): the printer is still there.
      const auto setup = installed_ ? PrintSetup::ready : hooks_.install ? hooks_.install() : PrintSetup::failed;
      installed_ = setup == PrintSetup::ready;
      const std::string queue = installed_ ? "{\"type\":\"print.queue\",\"state\":\"ready\"}"
                                           : std::string("{\"type\":\"print.queue\",\"state\":\"unavailable\",\"reason\":\"") + printSetupReason(setup) + "\"}";
      (void)send_(queue);
      return true;
    }
    if (!ready_) return false;
    const auto id = value.get("jobId").string();
    if (type == "print.ack") {
      const double offset = value.get("offset").number(-1);
      if (active_ && id == active_->id && std::isfinite(offset) && std::floor(offset) == offset && offset > double(acked_) && offset <= double(sent_)) acked_ = uint64_t(offset);
      else confirmed(id, offset);
      return true;
    }
    if (type == "print.cancel") {
      if (active_ && id == active_->id) { recordPrintEvent(PrintStage::cancelled, true); active_.reset(); }
      else confirmed(id);
      return true;
    }
    if (type == "print.result") {
      confirmed(id);
      const auto result = value.get("result").string();
      const auto stage = result == "printed" ? PrintStage::resultPrinted : result == "saved" ? PrintStage::resultSaved : result == "cancelled" ? PrintStage::resultCancelled : PrintStage::resultFailed;
      recordPrintEvent(stage, stage == PrintStage::resultPrinted || stage == PrintStage::resultSaved);
      return true;
    }
    return true;  // nothing else is relayed to the Host
  }
  // A document from the spooler (dropped when the queue is not installed).
  void offer(PrintJob job) {
    if (!installed_) return;
    if (job.size > maxJobBytes_) { skipped("print_job_too_large"); return; }
    queue_.push_back(std::move(job));
  }
  // A document the Host received but cannot offer (fixed reason).
  void skipped(const char* reason) {
    if (!installed_) return;
    pendingNotices_.push_back(std::string("{\"type\":\"print.skipped\",\"reason\":\"") + reason + "\"}");
  }
  // Sends what the window and the channel allow now.
  void pump() {
    if (!ready_ || !installed_) return;
    for (const auto now = std::chrono::steady_clock::now(); !ended_.empty(); ended_.pop_front()) {
      const auto age = now - ended_.front().at;
      if (age < endedKeep && (age < endedYield || !hooks_.full || !hooks_.full())) break;
    }
    while (!pendingNotices_.empty()) { if (!send_(pendingNotices_.front())) return; pendingNotices_.pop_front(); }
    std::vector<uint8_t> buffer;
    for (;;) {
      if (!active_) {
        if (queue_.empty()) return;
        active_ = std::move(queue_.front()); queue_.pop_front(); sent_ = acked_ = 0; headerSent_ = false;
      }
      if (!headerSent_) {
        if (!send_("{\"type\":\"print.job\",\"jobId\":" + jsonQuote(active_->id) + ",\"format\":\"pdf\",\"size\":" + std::to_string(active_->size) + ",\"title\":" + jsonQuote(active_->title) + '}')) return;
        headerSent_ = active_->announced = true;
      }
      while (sent_ < active_->size) {
        const size_t count = size_t(std::min<uint64_t>(chunkBytes_, active_->size - sent_));
        if (sent_ + count - acked_ > uint64_t(chunkBytes_) * windowChunks_) return;  // waiting for acknowledgements
        buffer.resize(count);
        std::string data;
        try { if (!active_->read(sent_, buffer.data(), count)) throw std::runtime_error("read"); data = printBase64(buffer.data(), count); }
        catch (...) { recordPrintEvent(PrintStage::readFailed, false); (void)send_("{\"type\":\"print.cancel\",\"jobId\":" + jsonQuote(active_->id) + '}'); active_.reset(); break; }
        if (!send_("{\"type\":\"print.chunk\",\"jobId\":" + jsonQuote(active_->id) + ",\"offset\":" + std::to_string(sent_) + ",\"data\":\"" + data + "\"}")) return;
        sent_ += count;
      }
      if (!active_) continue;
      if (!send_("{\"type\":\"print.end\",\"jobId\":" + jsonQuote(active_->id) + ",\"sha256\":\"" + active_->sha256 + "\"}")) return;
      recordPrintEvent(PrintStage::delivered, true);
      ended_.push_back({std::move(*active_), std::chrono::steady_clock::now()});
      active_.reset();
    }
  }
  // print-hold-v1: the channel is lost and the printer stays. Documents the client has not confirmed go again
  // from their beginning, in the order they were printed, after the next print.ready. How many it had heard of.
  size_t detach() {
    // One document never takes channel after channel with it.
    const auto back = [&](PrintJob job) { if (++job.losses < printMaxLosses) queue_.push_front(std::move(job)); else skipped("print_job_failed"); };
    if (active_) back(std::move(*active_));
    for (; !ended_.empty(); ended_.pop_back()) back(std::move(ended_.back().job));
    active_.reset(); ready_ = headerSent_ = false; sent_ = acked_ = 0;
    return size_t(std::count_if(queue_.begin(), queue_.end(), [](const PrintJob& job) { return job.announced; }));
  }
  // The channel ended (revocation, session end, failure): no printer remains.
  void closed() {
    if (installed_ && hooks_.remove) hooks_.remove();
    if (ready_) recordPrintEvent(PrintStage::channelClosed, true, 0, uint32_t(queue_.size() + (active_ ? 1 : 0)));
    installed_ = false; ready_ = false; active_.reset(); queue_.clear(); ended_.clear(); pendingNotices_.clear();
  }
  std::chrono::milliseconds endedKeep = printEndedKeep, endedYield = printEndedYield;
  bool installed() const { return installed_; }
  bool ready() const { return ready_; }
  bool busy() const { return active_.has_value() || !queue_.empty() || !pendingNotices_.empty(); }
  // channel-resume-v1: documents the client never heard of (waiting, or taken up but not announced yet).
  // The ones it heard of it counts itself when the pair ends.
  size_t unsent() const { return size_t(std::count_if(queue_.begin(), queue_.end(), [](const PrintJob& job) { return !job.announced; })) + (active_ && !headerSent_ ? 1 : 0); }
 private:
  // Sent to its end; kept until the client has it all (its last acknowledgement, a result or a cancel).
  struct Ended { PrintJob job; std::chrono::steady_clock::time_point at; };
  std::deque<Ended> ended_;
  void confirmed(const std::string& id, double offset = -1) {
    const auto found = std::find_if(ended_.begin(), ended_.end(), [&](const Ended& value) { return value.job.id == id; });
    if (found != ended_.end() && (offset < 0 || offset == double(found->job.size))) ended_.erase(found);
  }
  std::string sessionId_; Send send_; Hooks hooks_;
  bool ready_ = false, installed_ = false, headerSent_ = false;
  size_t chunkBytes_ = 131072, windowChunks_ = 8; uint64_t maxJobBytes_ = printMaxJobBytes;
  std::optional<PrintJob> active_; std::deque<PrintJob> queue_; std::deque<std::string> pendingNotices_;
  uint64_t sent_ = 0, acked_ = 0;
};

// --- Loopback listener (the spooler's RAW port) -------------------------------
class PrintListener {
 public:
  struct Access {
    std::function<bool(SOCKET)> trusted = [](SOCKET socket) { return printTrustedSpooler(printLoopbackPeerProcess(socket)); };
    std::function<std::string()> title;
    std::function<std::shared_ptr<PrintJobFile>()> file;
  };
  using Deliver = std::function<void(PrintJob)>;
  using Skip = std::function<void(const char*)>;
  ~PrintListener() { stop(); }
  // Listens on 127.0.0.1 at a free port; returns it, or 0.
  uint16_t start(Access access, Deliver deliver, Skip skip, std::shared_ptr<PrintBudget> budget) {
    stop();
    SOCKET listener = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_NO_HANDLE_INHERIT | WSA_FLAG_OVERLAPPED);
    if (listener == INVALID_SOCKET) return 0;
    BOOL exclusive = TRUE; sockaddr_in address{}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_LOOPBACK); address.sin_port = 0;
    int size = sizeof(address);
    if (setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) ||
        bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) || listen(listener, 4) ||
        getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size) || !address.sin_port) { closesocket(listener); return 0; }
    access_ = std::move(access); deliver_ = std::move(deliver); skip_ = std::move(skip); budget_ = std::move(budget);
    listener_ = listener; stopped_ = false;
    thread_ = std::thread([this] { run(); });
    return ntohs(address.sin_port);
  }
  void stop() {
    stopped_ = true;
    { std::lock_guard lock(clientMutex_); if (client_ != INVALID_SOCKET) shutdown(client_, SD_BOTH); }
    if (thread_.joinable()) thread_.join();
    if (listener_ != INVALID_SOCKET) { closesocket(listener_); listener_ = INVALID_SOCKET; }
  }
 private:
  Access access_; Deliver deliver_; Skip skip_; std::shared_ptr<PrintBudget> budget_;
  SOCKET listener_ = INVALID_SOCKET; std::mutex clientMutex_; SOCKET client_ = INVALID_SOCKET; std::atomic<bool> stopped_{true}; std::thread thread_;
  // Any local program can connect to the port; a refused peer is recorded at most once a minute,
  // with how many were refused quietly since (`expected`).
  uint64_t lastRejectRecord_ = 0; uint32_t quietRejects_ = 0;
 public:
  static constexpr uint64_t rejectRecordIntervalMs = 60000;
  // Records a refused peer unless one was recorded within the interval. True when recorded.
  bool noteRejected(uint64_t now = GetTickCount64()) noexcept {
    if (lastRejectRecord_ && now >= lastRejectRecord_ && now - lastRejectRecord_ < rejectRecordIntervalMs) { if (quietRejects_ < UINT32_MAX) ++quietRejects_; return false; }
    recordPrintEvent(PrintStage::peerRejected, false, 0, quietRejects_);
    lastRejectRecord_ = now ? now : 1; quietRejects_ = 0; return true;
  }
 private:
  void run() {
    while (!stopped_) {
      // No room: leave the spooler's connection waiting (its document stays
      // queued in the VM) instead of accepting what cannot be kept.
      if (budget_ && !budget_->room()) { Sleep(100); continue; }
      fd_set readable; FD_ZERO(&readable); FD_SET(listener_, &readable); timeval wait{0, 200000};
      const int ready = select(0, &readable, nullptr, nullptr, &wait);
      if (ready < 0) break;
      if (!ready || stopped_) continue;
      const SOCKET client = accept(listener_, nullptr, nullptr);
      if (client == INVALID_SOCKET) continue;
      { std::lock_guard lock(clientMutex_); client_ = client; }
      if (!stopped_) try { receive(client); } catch (...) { }
      { std::lock_guard lock(clientMutex_); client_ = INVALID_SOCKET; }
      shutdown(client, SD_BOTH); closesocket(client);
    }
  }
  void receive(SOCKET client) {
    if (!access_.trusted || !access_.trusted(client)) { noteRejected(); return; }
    DWORD timeout = 120000; setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
    const auto title = access_.title ? access_.title() : std::string();
    auto file = access_.file ? access_.file() : nullptr;
    const bool storage = file != nullptr;
    bool tooLarge = false; uint64_t total = 0; std::vector<uint8_t> buffer(65536);
    for (;;) {
      const int count = recv(client, reinterpret_cast<char*>(buffer.data()), int(buffer.size()), 0);
      if (count == 0) break;                    // the spooler finished this document
      if (count < 0 || stopped_) {              // failed or stopping: nothing is offered
        // The spooler stopped sending mid-document for two minutes: the user is told, not left
        // waiting for a page that never comes. A reset (the job was
        // cancelled in the VM) stays quiet.
        if (count < 0 && !stopped_ && total && WSAGetLastError() == WSAETIMEDOUT) { recordPrintEvent(PrintStage::readFailed, false); skip_("print_job_failed"); }
        return;
      }
      total += uint64_t(count);
      if (file && total > printMaxJobBytes) { file.reset(); tooLarge = true; }
      if (file && !file->append(buffer.data(), size_t(count))) { file.reset(); }
    }
    if (!total) return;
    if (tooLarge) { recordPrintEvent(PrintStage::tooLarge, false); skip_("print_job_too_large"); return; }
    if (!file) { recordPrintEvent(storage ? PrintStage::storageFull : PrintStage::storageUnavailable, false); skip_("print_storage_unavailable"); return; }
    PrintJob job; job.id = utf8(randomName()); job.size = file->size(); job.sha256 = file->finish(); job.title = title;
    job.read = [file](uint64_t offset, uint8_t* out, size_t size) { return file->read(offset, out, size); };
    job.owner = file;
    recordPrintEvent(PrintStage::received, true);
    deliver_(std::move(job));
  }
};

// --- Relay channel (Host side of the session's print socket pair) -------------
class PrintChannel {
 public:
  using Receive = std::function<void(const std::string&)>;
  static constexpr size_t maximumSend = 200000, maximumQueue = 3 * 1024 * 1024;
  ~PrintChannel() { stop(); }
  void stop() { std::lock_guard lifecycle(lifecycle_); close(); if (thread_.joinable()) thread_.join(); receive_ = {}; }
  // Queues one message; false (nothing queued) when the queue is full now.
  bool trySend(const std::string& json) {
    { std::lock_guard lock(mutex_); if (stopped_ || json.size() > maximumSend || bytes_ + json.size() > maximumQueue || queue_.size() >= 64) return false; queue_.push_back(json); bytes_ += json.size(); }
    condition_.notify_one(); return true;
  }
  void start(const Credentials& credentials, const std::string& sessionId, const std::string& url, Receive receive) {
    std::lock_guard lifecycle(lifecycle_); stop();
    if(!credentialOrigin(credentials).relayMatches(url,"/api/v1/hosts/sessions/"+sessionId+"/print"))throw std::runtime_error("Invalid print relay URL");
    receive_ = std::move(receive); stopped_ = false; status_ = 0;
    thread_ = std::thread([this, credentials, sessionId] {
      std::thread sender;
      try {
        const auto origin=verifiedCredentialOrigin(credentials); Internet session(httpSession()), connection(WinHttpConnect(session.handle, origin.hostname.c_str(), origin.port, 0));
        const auto path = L"/api/v1/hosts/sessions/" + wide(sessionId) + L"/print";
        Internet request(WinHttpOpenRequest(connection.handle, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, origin.flags()));
        DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER; winCheck(WinHttpSetOption(request.handle, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects)), "Print relay redirects");
        winCheck(WinHttpSetOption(request.handle, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0), "Print relay WebSocket");
        const auto authorization = L"Authorization: Host " + wide(credentials.token) + L"\r\n";
        RoutedSideDial dial(request.handle, RouteSide::print, &stopped_);
        winCheck(WinHttpSendRequest(request.handle, authorization.c_str(), DWORD(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0), "Print relay connect");
        winCheck(WinHttpReceiveResponse(request.handle, nullptr), "Print relay response"); dial.answered();
        DWORD status = 0, length = sizeof(status);
        winCheck(WinHttpQueryHeaders(request.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &length, WINHTTP_NO_HEADER_INDEX), "Print relay status");
        status_ = status;
        if (status != 101) throw std::runtime_error("Print relay unavailable");
        const auto web = WinHttpWebSocketCompleteUpgrade(request.handle, 0); if (!web) winCheck(FALSE, "Print relay upgrade");
        if (stopped_) { WinHttpCloseHandle(web); throw std::runtime_error("Print relay stopped"); }
        socket_ = web;
        sender = std::thread([this] {
          try {
            while (!stopped_) {
              std::string json;
              { std::unique_lock lock(mutex_); condition_.wait(lock, [this] { return stopped_ || !queue_.empty(); }); if (stopped_) break; json = std::move(queue_.front()); queue_.pop_front(); bytes_ -= json.size(); }
              // Fragments of at most 8 KiB (websocket_send.hpp): a print chunk of up to 200 KB would otherwise take
              // WinHTTP's answer to the relay's ping inside it, and the relay would drop the pair.
              const auto socket = socket_.load();
              if (!socket || sendWebSocketMessageOn(socket, true, json.data(), json.size()) != NO_ERROR) break;
            }
          } catch (...) { }
          close();
        });
        std::array<char, 16384> buffer{}; std::string json;
        while (!stopped_) {
          DWORD count = 0; WINHTTP_WEB_SOCKET_BUFFER_TYPE type{}; const auto socket = socket_.load();
          if (!socket || WinHttpWebSocketReceive(socket, buffer.data(), DWORD(buffer.size()), &count, &type) != NO_ERROR || type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) break;
          if (type != WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE && type != WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) throw std::runtime_error("Non-JSON print relay payload");
          if (json.size() + count > 65000) throw std::runtime_error("Print relay message exceeds bounds");
          json.append(buffer.data(), count);
          if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) {
            if (JsonParser::parse(json).get("type").string().rfind("print.", 0) != 0) throw std::runtime_error("Unexpected print relay message");
            if (receive_) receive_(json);
            json.clear();
          }
        }
      } catch (...) { }
      close(); if (sender.joinable()) sender.join();
      if (receive_) try { receive_("{\"type\":\"print.channel.closed\"}"); } catch (...) { }
    });
  }
  // channel-resume-v1: the Broker answered the last dial with a refusal (not "not now", not a lost network).
  bool refused() const { return channelDialRefused(status_.load()); }
 private:
  std::atomic<DWORD> status_{0};
  std::atomic<bool> stopped_{true}; std::atomic<HINTERNET> socket_{nullptr}; std::thread thread_; Receive receive_;
  std::mutex mutex_; std::recursive_mutex lifecycle_; std::condition_variable condition_; std::deque<std::string> queue_; size_t bytes_ = 0;
  void close() { stopped_ = true; if (const auto socket = socket_.exchange(nullptr)) WinHttpCloseHandle(socket); { std::lock_guard lock(mutex_); queue_.clear(); bytes_ = 0; } condition_.notify_all(); }
};

// One at a time: a session making or removing its printer, and the look at what earlier ones left. `live`: a session has its
// printer; nothing is left over then, and the default belongs to that session.
struct PrintQueueTurn { std::mutex lock; bool live = false; };
inline PrintQueueTurn& printQueueTurn() { static PrintQueueTurn turn; return turn; }
// Wakes PrintLeftoverSweep: a user signed in, or a printer was left for later (`printLeftoversDue`).
inline HANDLE printLeftoversEvent() { static const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr); return event; }
inline std::atomic<bool>& printLeftoversDue() { static std::atomic<bool> due{true}; return due; }
inline void printUserSignedIn() { if (const HANDLE event = printLeftoversEvent()) SetEvent(event); }

// --- One stream session's printer redirection ---------------------------------
class PrintRedirection {
 public:
  struct Options {
    PrintSpoolerAccess spooler = nativePrintSpoolerAccess();
    std::function<std::optional<std::wstring>(DWORD)> userSid = printSessionUserSid;
    std::filesystem::path storage = printJobDirectory();
    bool secureStorage = true;
    // Claim / release / recover the default printer as the session user; a DefaultPrinterResult code.
    std::function<uint32_t(DWORD session, const char* op, const service_workers::DriveCleanupPermit* owner)> defaultPrinter = runPrintDefault;
    std::function<bool(SOCKET)> trusted = [](SOCKET socket) { return printTrustedSpooler(printLoopbackPeerProcess(socket)); };
    std::chrono::milliseconds hold = printHold;
    std::function<bool(const std::string&)> send;  // tests: takes the messages instead of the channel
  };
  ~PrintRedirection() { stop(); }
  void start(const Credentials& credentials, const std::string& sessionId, const std::string& url, DWORD windowsSession, Options options = {}) {
    std::lock_guard lifecycle(lifecycle_);
    stop();
    { std::lock_guard lock(mutex_); inbox_.clear(); arrivals_.clear(); skips_.clear(); closed_ = held_ = false; finalError_ = timedOut_ = false; }
    credentials_ = credentials; url_ = url; if (!redialling_) carried_ = 0;
    options_ = std::move(options); sessionId_ = sessionId; windowsSession_ = windowsSession; stopped_ = false;
    channel_.start(credentials, sessionId, url, [this](const std::string& json) { receive(json); });
    controller_ = std::thread([this] { run(); });
  }
  void stop() {
    std::lock_guard lifecycle(lifecycle_);
    { std::lock_guard lock(mutex_); stopped_ = true; }
    wake_.notify_all();
    channel_.stop();
    if (controller_.joinable()) controller_.join();
  }
  // Nobody waits for this printer any longer (SessionPrinter::close). A leave to start a helper while the service ends,
  // kept by a printer that waits for the spooler, would hold the service's end.
  void abandon() { std::lock_guard lock(mutex_); owner_.reset(); }
  bool active() const { return !stopped_; }
  // channel-resume-v1 (channel_redial.hpp): a fresh pair for the same session after the channel ended for a
  // transport reason. A printer that is held goes on with its documents. Without a hold (its time is over) the
  // new pair makes the printer again, and documents the client never heard of, dropped with the old one, are
  // said once (print.skipped), so nothing is lost silently.
  void redial() {
    std::lock_guard lifecycle(lifecycle_);
    if (url_.empty()) throw std::runtime_error("print_not_started");
    bool waiting; { std::lock_guard lock(mutex_); waiting = held_; }
    // The old channel's last word comes before the new one's first.
    if (waiting) channel_.stop();
    if (waiting && attach()) {
      try { channel_.start(credentials_, sessionId_, url_, [this](const std::string& json) { receive(json); }); }
      catch (...) { receive("{\"type\":\"print.error\"}"); throw; }
      return;
    }
    const auto credentials = credentials_; const auto sessionId = sessionId_; const auto url = url_; auto options = options_;
    redialling_ = true;
    try { start(credentials, sessionId, url, windowsSession_, std::move(options)); } catch (...) { redialling_ = false; throw; }
    redialling_ = false;
  }
  // Told when the channel ended by itself (never by stop()). `transient`: the same session may pair again.
  // Called on the controller thread after it let everything go; it must not block.
  void onEnded(std::function<void(bool transient)> hook) { std::lock_guard lock(mutex_); ended_ = std::move(hook); }
 private:
  Credentials credentials_; std::string url_; std::function<void(bool)> ended_; bool redialling_ = false; std::atomic<size_t> carried_{0};
  std::recursive_mutex lifecycle_;
  Options options_; std::string sessionId_; DWORD windowsSession_ = 0xffffffff;
  PrintChannel channel_; PrintListener listener_; std::thread controller_;
  std::mutex mutex_; std::condition_variable wake_; std::deque<Json> inbox_; std::deque<PrintJob> arrivals_; std::deque<const char*> skips_;
  // held_: the printer waits for the session's next channel. timedOut_: the PC took nothing for a minute; its
  // document is not sent to it once more.
  bool finalError_ = false, timedOut_ = false, held_ = false;
  std::shared_ptr<const service_workers::DriveCleanupPermit> owner_;
  std::atomic<bool> closed_{false}, stopped_{true};
  bool attach() {
    { std::lock_guard lock(mutex_); if (!held_ || stopped_) return false; held_ = closed_ = finalError_ = timedOut_ = false; inbox_.clear(); }
    wake_.notify_all(); return true;
  }
  friend struct PrintEndOrderTestAccess;  // Exercise the actual receiver and controller without a socket.
  void receive(const std::string& json) {
    Json value; try { value = JsonParser::parse(json); } catch (...) { value = JsonParser::parse("{\"type\":\"print.error\"}"); }
    const auto type = value.get("type").string();
    {
      std::lock_guard lock(mutex_);
      // The receiver can report both the error and the close before the controller
      // wakes. Keep a final reason even when the ordinary inbox is full or discarded.
      if (type == "print.error") {
        const auto reason = value.get("reason").string();
        if (!channelEndTransient("print", reason)) finalError_ = true;
        if (reason == "print_timeout") timedOut_ = true;
        closed_ = true;
      } else if (type == "print.channel.closed") closed_ = true;
      else if (!closed_) {
        if (inbox_.size() >= 256) { finalError_ = true; closed_ = true; }
        else inbox_.push_back(std::move(value));
      }
    }
    wake_.notify_all();
  }
  // Says what the client has of a document; it counts even when the channel ended right behind it.
  static bool confirms(const Json& message) { const auto type = message.get("type").string(); return type == "print.ack" || type == "print.cancel" || type == "print.result"; }
  static void defaultResult(uint32_t code) {
    if (code >= uint32_t(PrintStage::defaultClaimed) && code <= uint32_t(PrintStage::defaultRecovered)) {
      const bool failed = code == uint32_t(PrintStage::defaultFailed);
      // A failure carries its reason (DefaultFailure) and Windows error; a default that stayed as it is, why.
      recordPrintEvent(PrintStage(code), !failed, failed || code == uint32_t(PrintStage::defaultKept) ? printDefaultDetail().reason : 0, 0, failed ? printDefaultDetail().win32 : 0);
    }
  }
  void run() {
    auto budget = std::make_shared<PrintBudget>();
    PrintQueueKeeper keeper(options_.spooler);
    std::unique_ptr<PrintJobStore> store;
    PrintSessionCore::Hooks hooks;
    // Taken now: the default printer is given back also when this ends because the service does.
    try { if (auto permit = service_workers::admitCurrentDriveCleanupOwner()) { auto owner = std::make_shared<const service_workers::DriveCleanupPermit>(std::move(*permit)); std::lock_guard lock(mutex_); owner_ = std::move(owner); } } catch (...) { }
    hooks.install = [&]() -> PrintSetup {
      std::lock_guard turn(printQueueTurn().lock);
      const auto sid = options_.userSid ? options_.userSid(windowsSession_) : std::nullopt;
      if (!sid) { recordPrintEvent(PrintStage::userUnavailable, false); return PrintSetup::failed; }
      try { store = std::make_unique<PrintJobStore>(options_.storage, budget, options_.secureStorage); }
      catch (...) { recordPrintEvent(PrintStage::storageUnavailable, false); return PrintSetup::failed; }
      PrintListener::Access access;
      access.trusted = options_.trusted;
      access.title = [this] { try { return printTitle(options_.spooler.printingTitle ? options_.spooler.printingTitle(printQueueName) : std::wstring()); } catch (...) { return std::string(); } };
      access.file = [&store] { return store ? store->create() : nullptr; };
      const auto port = listener_.start(std::move(access),
          [this](PrintJob job) { { std::lock_guard lock(mutex_); arrivals_.push_back(std::move(job)); } wake_.notify_all(); },
          [this](const char* reason) { { std::lock_guard lock(mutex_); if (skips_.size() < 16) skips_.push_back(reason); } wake_.notify_all(); }, budget);
      if (!port) { recordPrintEvent(PrintStage::listenerFailed, false, DWORD(WSAGetLastError())); return PrintSetup::failed; }
      const auto setup = keeper.install(*sid, port, [&] {
        const auto result = options_.defaultPrinter ? options_.defaultPrinter(windowsSession_, "prepare", nullptr) : 0;
        return acceptPrintRecovery(result);
      });
      if (setup != PrintSetup::ready) listener_.stop();
      else { printQueueTurn().live = true; defaultResult(options_.defaultPrinter ? options_.defaultPrinter(windowsSession_, "claim", nullptr) : 0); }
      return setup;
    };
    // Try release while ownership is still observable. Revocation still takes
    // the queue away from its port if restoration fails. With the user signed out
    // the queue waits for them; after any other failure it is removed, a later
    // recovery cannot invent ownership, and the user's later default is kept.
    hooks.remove = [&] {
      std::lock_guard turn(printQueueTurn().lock);
      auto owner = [this] { std::lock_guard lock(mutex_); return owner_; }();
      const auto released = options_.defaultPrinter ? options_.defaultPrinter(windowsSession_, "release", owner.get()) : 0;
      owner.reset(); defaultResult(released);
      const bool left = keeper.remove(printDefaultLater(released, printDefaultDetail().reason));
      printQueueTurn().live = false;
      if (left) printLeftoversDue() = true;
      if (printLeftoversDue()) printUserSignedIn();  // the sweep looks at once, also at what it left while this printer was there
      listener_.stop();
    };
    hooks.full = [&] { return !budget->room(); };
    PrintSessionCore core(sessionId_, [this](const std::string& message) { return !closed_ && !stopped_ && (options_.send ? options_.send(message) : channel_.trySend(message)); }, std::move(hooks));
    bool violated = false, over = false; std::optional<std::chrono::steady_clock::time_point> until; size_t again = 0;
    const auto serve = [&] {
      for (;;) {
        std::deque<Json> messages; std::deque<PrintJob> jobs; std::deque<const char*> skips;
        {
          std::unique_lock lock(mutex_);
          wake_.wait_for(lock, std::chrono::milliseconds(core.busy() ? 20 : 500), [this] { return stopped_ || closed_ || !inbox_.empty() || !arrivals_.empty() || !skips_.empty(); });
          if (closed_ || stopped_) break;
          messages.swap(inbox_); jobs.swap(arrivals_); skips.swap(skips_);
        }
        for (auto& message : messages) {
          if (stopped_) break;
          if (closed_ && !(core.ready() && confirms(message))) continue;
          if (!core.message(message)) { violated = true; break; }
        }
        // What was taken from the lists above stays with the core, also when the channel just ended.
        for (auto& job : jobs) core.offer(std::move(job));
        for (const auto* reason : skips) core.skipped(reason);
        if (violated || closed_ || stopped_) break;
        if (until && core.ready()) { until.reset(); recordPrintEvent(PrintStage::heldResumed, true, 0, uint32_t(again)); }
        // Documents dropped with the pair this one replaces, which the client never heard of: said once.
        if (carried_ && core.installed()) { carried_ = 0; core.skipped("print_job_failed"); }
        core.pump();
      }
    };
    for (;;) {
      serve();
      // print-hold-v1: the channel is gone. The printer and its documents wait for the next one, if there may be one.
      if (stopped_ || violated || !core.installed() || channel_.refused()) break;
      std::function<void(bool)> lost; std::deque<Json> last;
      {
        std::lock_guard lock(mutex_); const auto now = std::chrono::steady_clock::now();
        if (finalError_ || timedOut_ || !ended_) break;
        if (!until) until = now + options_.hold;
        if (now >= *until) break;
        held_ = true; lost = ended_; last.swap(inbox_);
      }
      // What the client still said about its documents counts: one it has is not sent again.
      for (const auto& message : last) if (core.ready() && confirms(message)) (void)core.message(message);
      again = core.detach();
      lost(true);
      std::unique_lock lock(mutex_);
      wake_.wait_until(lock, *until, [this] { return stopped_ || !held_; });
      if (stopped_) break;
      if (held_) { held_ = false; over = true; break; }
    }
    if (over) recordPrintEvent(PrintStage::heldOver, false, 0, uint32_t(again + core.unsent()));
    const bool own = stopped_ && !over;
    if (!own) carried_ += core.unsent();
    core.closed();
    listener_.stop();
    channel_.stop();
    { std::lock_guard lock(mutex_); if (!own) carried_ += arrivals_.size(); arrivals_.clear(); skips_.clear(); inbox_.clear(); owner_.reset(); }
    store.reset();
    // An end of its own (not stop()) is reported once everything is let go: a refused dial, a violation or a
    // reason of the pair's own is final.
    std::function<void(bool)> hook;
    bool transient = false;
    if (!own && !over && !stopped_) { std::lock_guard lock(mutex_); hook = ended_; transient = !violated && !channel_.refused() && !finalError_; }
    if (hook) hook(transient);
  }
};

// The printer of the service bridge's streams. PrintRedirection waits for its controller, and that for the Print Spooler,
// without a limit: a spooler that hangs holds it until it goes on or its process ends. The bridge calls from the thread that
// keeps the Host's channel and from the stream's relay, which must go on. So the calls run on a thread of their own, one after
// the other: a start and a fresh pair return at once, and an end waits for the printer to be gone, `endWait` at most. A
// printer that is still there then goes when the spooler lets it, before the next stream's printer comes.
class SessionPrinter {
 public:
  static constexpr std::chrono::milliseconds endWait{5000};
  explicit SessionPrinter(std::shared_ptr<PrintRedirection> printer = std::make_shared<PrintRedirection>(), std::chrono::milliseconds wait = endWait)
      : wait_(wait), work_(std::make_shared<Work>()) { work_->printer = std::move(printer); }
  ~SessionPrinter() { close(); }
  SessionPrinter(const SessionPrinter&) = delete; SessionPrinter& operator=(const SessionPrinter&) = delete;
  void start(const Credentials& credentials, const std::string& sessionId, const std::string& url, DWORD windowsSession) {
    begin([=](PrintRedirection& printer) { printer.start(credentials, sessionId, url, windowsSession); });
  }
  void redial() { begin([](PrintRedirection& printer) { printer.redial(); }); }
  void onEnded(std::function<void(bool transient)> hook) {
    const bool redials = bool(hook);
    { std::lock_guard lock(hook_->mutex); hook_->call = std::move(hook); }
    if (!redials) { work_->printer->onEnded({}); return; }
    work_->printer->onEnded([to = hook_](bool transient) { std::lock_guard lock(to->mutex); if (to->call) to->call(transient); });
  }
  void stop() {
    Work& work = *work_; std::unique_lock lock(work.mutex);
    if (!thread_.joinable()) return;  // no stream has had a printer
    work.next = {};                   // what has not begun yet belongs to the stream that ends
    if (!work.ending) { work.ending = true; work.until = std::chrono::steady_clock::now() + wait_; work.changed.notify_all(); }
    if (work.changed.wait_until(lock, work.until, [&] { return !work.ending; }) || std::exchange(work.silent, true)) return;
    lock.unlock(); recordPrintEvent(PrintStage::spoolerSilent, false, 2);
  }
  // The bridge goes: its hook is not called any more when this returns. A printer the spooler still holds is left to its
  // thread, which owns all it uses; what the service's end cuts off goes at its next start (PrintLeftoverSweep).
  void close() {
    { std::lock_guard lock(hook_->mutex); hook_->call = {}; }
    stop();
    bool held;
    { std::lock_guard lock(work_->mutex); work_->closing = true; held = work_->ending; }
    work_->changed.notify_all();
    if (!thread_.joinable()) return;
    if (held) { work_->printer->abandon(); thread_.detach(); } else thread_.join();
  }
 private:
  friend struct PrintEndOrderTestAccess;
  using Step = std::function<void(PrintRedirection&)>;
  struct Hook { std::mutex mutex; std::function<void(bool)> call; };
  struct Work {
    std::shared_ptr<PrintRedirection> printer; std::mutex mutex; std::condition_variable changed; std::chrono::steady_clock::time_point until{};
    Step next; bool ending = false, silent = false, closing = false;
  };
  const std::chrono::milliseconds wait_; std::shared_ptr<Work> work_; std::shared_ptr<Hook> hook_ = std::make_shared<Hook>(); std::thread thread_;
  void begin(Step step) {
    { std::lock_guard lock(work_->mutex); if (work_->closing) return; if (!thread_.joinable()) thread_ = std::thread([work = work_] { run(*work); }); work_->next = std::move(step); }
    work_->changed.notify_all();
  }
  static void run(Work& work) {
    std::unique_lock lock(work.mutex);
    for (;;) {
      work.changed.wait(lock, [&] { return work.ending || work.next || work.closing; });
      const bool end = work.ending; Step step;
      if (!end) { if (!work.next) return; step = std::exchange(work.next, {}); }
      lock.unlock();
      try { if (end) work.printer->stop(); else step(*work.printer); } catch (...) { recordPrintEvent(PrintStage::channelClosed, false); }
      step = {};  // the session's credentials
      lock.lock();
      if (end) { work.ending = work.silent = false; work.changed.notify_all(); }
    }
  }
};

// Printers, ports and documents left by a session that did not end in the ordinary way (a crash, a restart of Windows, a
// sign-out), and the default printer such a session left behind.
struct PrintUser { DWORD session = 0; std::wstring sid; };
struct PrintLeftoverAccess {
  PrintSpoolerAccess spooler;
  std::function<std::optional<PrintUser>()> user;     // signed in at the console, with their settings loaded
  std::function<uint32_t(DWORD session)> recover;     // runPrintDefault "recover"; its reason in printDefaultDetail()
  std::function<uint32_t()> documents;                // removes left documents; asked at the service start
  std::function<bool(DWORD ms)> wait;                 // true: the service is ending
};
enum class PrintLeftovers { settled, live, nobody, waiting, again };
// The default goes back first, then the printer: between the two a program that asks for the default still finds one. With
// nobody signed in the printer waits off its port (`nobody`), and so does one made for somebody else (`waiting`). `live`: a
// session has its printer, look when it ends. `again`: the default could not go back for a reason that passes
// (printDefaultLater), look soon; without `patient` the printer goes all the same, and the record stays for the next start.
inline PrintLeftovers settlePrintLeftovers(const PrintLeftoverAccess& access, bool serviceStart, bool patient = true) noexcept {
  try {
    PrintQueueKeeper keeper(access.spooler);
    // Documents of a session that goes on are open and stay.
    if (serviceStart && access.documents) if (const auto removed = access.documents()) recordPrintEvent(PrintStage::leftovers, true, 0, removed);
    // nullopt: the answer may be another one in a moment (a record that is busy, a user who is just signing out).
    const auto look = [&](bool last) -> std::optional<PrintLeftovers> {
      const auto user = access.user();
      std::lock_guard turn(printQueueTurn().lock);
      if (printQueueTurn().live) return PrintLeftovers::live;  // that session settled the record before it made its printer
      uint32_t code = 0, waiting = 0; bool later = false;
      if (user) {
        printDefaultDetail() = {}; code = access.recover(user->session);
        const bool failed = code == uint32_t(DefaultPrinterResult::failed); later = printDefaultLater(code, printDefaultDetail().reason) && (patient || printDefaultDetail().reason == uint32_t(DefaultFailure::spoolerStopped));
        if (failed && !last) return std::nullopt;
        if (code >= uint32_t(PrintStage::defaultClaimed) && code <= uint32_t(PrintStage::defaultRecovered))
          recordPrintEvent(PrintStage(code), !failed, failed || code == uint32_t(PrintStage::defaultKept) ? printDefaultDetail().reason : 0, 0, failed ? printDefaultDetail().win32 : 0);
      }
      // Only this user's printer goes. Where it names nobody, a settled record was about it.
      const bool settled = code == uint32_t(DefaultPrinterResult::recovered) || code == uint32_t(DefaultPrinterResult::kept);
      const auto removed = keeper.removeLeftovers([&](const std::wstring& name) { return user && !later && (!access.spooler.madeFor || access.spooler.madeFor(name, user->sid).value_or(settled)); }, &waiting);
      if (removed) recordPrintEvent(PrintStage::leftovers, true, 0, removed);
      if (waiting && serviceStart) recordPrintEvent(PrintStage::queueWaits, true);
      return !user ? PrintLeftovers::nobody : later ? PrintLeftovers::again : waiting ? PrintLeftovers::waiting : PrintLeftovers::settled;
    };
    for (int attempt = 1;; ++attempt) {
      if (const auto seen = look(attempt == 3)) return *seen;
      if (access.wait(1000)) return PrintLeftovers::again;
    }
  } catch (...) { return PrintLeftovers::again; }
}
// Whoever is signed in at the console, once Windows has loaded their settings (it says "signed in" a little before that).
inline std::optional<PrintUser> printConsoleUser(const std::function<bool(DWORD)>& wait) {
  for (int attempt = 0; attempt < 60; ++attempt) {
    const DWORD session = WTSGetActiveConsoleSessionId();
    const auto sid = session && session != 0xffffffff ? printSessionUserSid(session) : std::nullopt;
    if (!sid) return std::nullopt;
    HKEY settings = nullptr;
    if (RegOpenKeyExW(HKEY_USERS, (*sid + L"\\Software\\Microsoft\\Windows NT\\CurrentVersion\\Windows").c_str(), 0, KEY_QUERY_VALUE, &settings) == ERROR_SUCCESS) { RegCloseKey(settings); return PrintUser{session, *sid}; }
    if (wait(500)) break;
  }
  return std::nullopt;
}
// How long until the next look by itself, after `looks` in a row: a reason that passes does so in seconds (a sign-out, a busy
// record) or with the spooler, which may start after this service or not at all.
inline constexpr unsigned printLeftoverLooks = 10;
inline DWORD printLeftoverRest(PrintLeftovers seen, bool spooler, unsigned looks) noexcept {
  return seen != PrintLeftovers::again ? INFINITE : spooler ? (looks < printLeftoverLooks ? 15000 : 60000) : looks < 45 ? 2000 : 60000;
}
inline PrintLeftoverAccess nativePrintLeftoverAccess(const std::function<bool(DWORD)>& wait) {
  PrintLeftoverAccess access;
  access.spooler = nativePrintSpoolerAccess(); access.wait = wait; access.user = [wait] { return printConsoleUser(wait); };
  access.recover = [](DWORD session) { return runPrintDefault(session, "recover"); };
  access.documents = [] { return PrintJobStore::sweep(printJobDirectory()); };
  return access;
}
// At the service start, and whenever a user signs in or a session left its printer for later.
class PrintLeftoverSweep {
 public:
  using Access = std::function<PrintLeftoverAccess(const std::function<bool(DWORD)>& wait)>;
  // The service ends. A look the spooler holds is left to its thread, which owns all it uses.
  ~PrintLeftoverSweep() {
    if (!thread_.joinable()) return;
    if (WaitForSingleObject(thread_.native_handle(), DWORD(SessionPrinter::endWait.count())) == WAIT_OBJECT_0) thread_.join(); else thread_.detach();
  }
  void start(HANDLE stopEvent, Access access = nativePrintLeftoverAccess) {
    HANDLE copy = nullptr;
    if (!stopEvent || !DuplicateHandle(GetCurrentProcess(), stopEvent, GetCurrentProcess(), &copy, SYNCHRONIZE, FALSE, 0)) return;
    thread_ = std::thread([stop = std::make_shared<WinHandle>(copy), access = std::move(access)] { run(stop, access); });
  }
 private:
  std::thread thread_;
  static void run(const std::shared_ptr<WinHandle>& stop, const Access& make) noexcept {
    const auto wait = [stop](DWORD ms) { return WaitForSingleObject(stop->value, ms) == WAIT_OBJECT_0; };
    PrintLeftoverAccess access;
    try { access = make(wait); } catch (...) { return; }
    HANDLE events[]{stop->value, printLeftoversEvent()};
    if (!events[1]) return;
    unsigned looks = 0; bool ran = false;
    for (bool start = true;;) {
      DWORD rest = INFINITE;
      if (printLeftoversDue().exchange(false)) {
        auto seen = PrintLeftovers::again; const bool spooler = access.spooler.spoolerRunning();
        if (spooler != ran) { looks = 0; ran = spooler; }
        if (spooler) {
          seen = settlePrintLeftovers(access, start, looks < printLeftoverLooks);
          // Woken by a sign-in that Windows does not show yet.
          for (int look = 0; !start && seen == PrintLeftovers::nobody && look < 5; ++look) { if (wait(1000)) return; seen = settlePrintLeftovers(access, false); }
          start = false;
        }
        rest = printLeftoverRest(seen, spooler, ++looks);
        if (seen != PrintLeftovers::settled) printLeftoversDue() = true;
      }
      const DWORD woken = WaitForMultipleObjects(2, events, FALSE, rest);
      if (woken == WAIT_OBJECT_0 + 1) looks = 0; else if (woken != WAIT_TIMEOUT) return;
    }
  }
};
}  // namespace host
