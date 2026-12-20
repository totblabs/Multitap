#pragma once
// print-v1: while a granted streaming session has the "Multitap 프린터 (PC)"
// queue, it is the session user's default printer in the VM, so printing goes to
// the user's PC without picking it.
//  * The default printer is a per-user setting (HKCU), so it is read and set
//    only by `MultitapHost.exe --print-default`, started by the service with the
//    session user's own token (the drive-v1 helper pattern), never as SYSTEM.
//  * Prepare (before the queue is made): the user's default is written down in
//    a per-user recovery record. GetDefaultPrinter is asked only here: without a
//    default, or when the one written down is a printer that is gone, Windows
//    picks one of the printers there are and keeps it. With our queue there it
//    would pick that one, and nobody would know the user's own any more.
//  * Claim (queue ready): the queue becomes the default; a default the user
//    chose since Prepare is the one saved. Release (session or grant ends,
//    before the queue is removed): the saved default returns only when the
//    default is still our queue; a default the user picked meanwhile is left
//    alone. Recover (Host start, the next sign-in, and the beginning of
//    Prepare): a record left by a crash, a restart of Windows or a sign-out in
//    the middle of a session is settled the same way. Until then the queue stays
//    (print_redirection.hpp, PrintLeftoverSweep): the first program that asks
//    for the default would otherwise make Windows pick one for good. With the
//    queue gone the saved default returns where the user's setting still names
//    the queue or nothing; another one was chosen since and stays.
//  * Nothing else is changed: "Windows가 기본 프린터 관리"
//    (LegacyDefaultPrinterMode) stays as the user has it.
//  * The record is opened with the same link-hardened file code as the display
//    scale record (DisplayScaleRecordFile). Diagnostics are fixed codes only.
#include "display_scale.hpp"
#include "drive_mount.hpp"
#include "print_queue_identity.hpp"
#include <winspool.h>
#pragma comment(lib, "winspool.lib")

namespace host {
// Fixed result codes (the same numbers as PrintStage in hostAction 240).
enum class DefaultPrinterResult : uint32_t { none = 0, claimed = 27, restored = 28, kept = 29, failed = 30, recovered = 31 };

// Why a step failed (hostAction 242 stage 30 error), so a field report can tell
// a helper that never ran from a record that could not be kept from a refused
// SetDefaultPrinter. 1..2 and 8 are set by the service when the helper does not
// answer; 3..7 by the helper's keeper. 9..12 say why a default stayed as it is
// (stage 29): no earlier one was known, its printer is gone, the default is not
// our queue any more, or the record could not be read as one (6 there: it is
// still written down, Windows does not take it now). 13 (stage 30):
// nobody can say what printers there are, the spooler does not run.
enum class DefaultFailure : uint32_t { none = 0, noSession = 1, helperFailed = 2, recordUnreadable = 3, recordNotWritten = 4, setRefused = 5, restoreRefused = 6, unexpected = 7, helperNotStarted = 8,
  previousUnknown = 9, previousGone = 10, changedSince = 11, recordUnusable = 12, spoolerStopped = 13 };

struct DefaultPrinterAccess {
  std::function<uint32_t()> lastError;                    // the Win32 error of the last failed set (optional)
  std::function<std::wstring()> current;                  // Windows' answer; without a default that exists it picks one and keeps it. "": no printer
  std::function<std::wstring()> named;                    // the user's setting as it is, also the name of a printer that is gone. "": none
  std::function<bool(const std::wstring&)> set;
  std::function<std::optional<bool>(const std::wstring&)> exists;  // nullopt: nobody can say (the spooler does not run)
  std::function<std::optional<PrintQueueBinding>(const std::wstring&)> binding;  // current local queue's actual driver and port
  std::function<std::optional<std::string>()> load;       // "" no record; nullopt unreadable
  std::function<bool(const std::string&)> save;           // "" removes the record
};

class DefaultPrinterKeeper {
 public:
  explicit DefaultPrinterKeeper(DefaultPrinterAccess access) : access_(std::move(access)) {}
  // Before the queue is made. The answer is that of recover(); the note is not a condition for printing.
  DefaultPrinterResult prepare() noexcept {
    const auto result = finish(true);
    try {
      // Their own printer cannot be the default now (a print server that does not answer). It stays written down, and this
      // session has its printer all the same.
      if (result == DefaultPrinterResult::failed && failure_ == DefaultFailure::restoreRefused && access_.save(recordText(refused_, {}))) return DefaultPrinterResult::kept;
      if (result == DefaultPrinterResult::failed) return result;
      auto now = access_.named();
      if (now.empty() || samePrintText(now, printQueueName) || access_.exists(now) == false) now = access_.current();
      if (!now.empty() && !samePrintText(now, printQueueName)) (void)access_.save(recordText(now, {}));
    } catch (...) { }
    return result;
  }
  DefaultPrinterResult claim() noexcept {
    failure_ = DefaultFailure::none; win32_ = 0;
    try {
      const auto record = access_.load();
      if (!record) return fail(DefaultFailure::recordUnreadable);
      std::wstring noted;
      if (!record->empty()) {
        if (const auto value = preparedNote(*record)) noted = *value;
        else if (settle(*record, true) == DefaultPrinterResult::failed) return DefaultPrinterResult::failed;
        failure_ = DefaultFailure::none;
      }
      const auto binding = access_.binding ? access_.binding(printQueueName) : std::nullopt;
      if (!binding || !printOwnedBinding(*binding)) return fail(DefaultFailure::unexpected);
      const auto now = access_.named();
      const std::wstring previous = now.empty() || samePrintText(now, printQueueName) || samePrintText(now, printLegacyQueueName) ? noted : now;
      // Another program may hold the note just written (a virus scanner); it says the same already, without the port.
      if (!access_.save(recordText(previous, binding->port)) && (noted.empty() || !samePrintText(previous, noted))) return fail(DefaultFailure::recordNotWritten);
      // Without the claim the note stays: the queue may be the default all the same, when Windows made it that itself.
      const auto noteOnly = [&] { (void)access_.save(previous.empty() ? std::string() : recordText(previous, {})); };
      const auto current = access_.binding(printQueueName);
      if (!current || !printOwnedBinding(*current) || !samePrintText(current->port, binding->port) || !samePrintText(access_.named(), now)) { noteOnly(); return fail(DefaultFailure::unexpected); }
      if (!access_.set(printQueueName)) { const auto error = access_.lastError ? access_.lastError() : 0; noteOnly(); return fail(DefaultFailure::setRefused, error); }
      // Windows keeps it somewhere else than where it is read: nobody could give it back later, so now.
      if (!samePrintText(access_.named(), printQueueName)) { if (!previous.empty()) (void)access_.set(previous); (void)access_.save(""); return fail(DefaultFailure::unexpected); }
      return DefaultPrinterResult::claimed;
    } catch (...) { return fail(DefaultFailure::unexpected); }
  }
  // Why the last operation failed, or why the default stayed as it is (none after a success).
  DefaultFailure failure() const { return failure_; }
  uint32_t win32() const { return win32_; }
  // Session end / revocation, with the queue still present.
  DefaultPrinterResult release() noexcept { return finish(false); }
  // A record left by a crash, with the queue possibly gone.
  DefaultPrinterResult recover() noexcept { return finish(true); }
 private:
  DefaultPrinterAccess access_; DefaultFailure failure_ = DefaultFailure::none; uint32_t win32_ = 0; std::wstring refused_;  // the printer Windows did not take
  DefaultPrinterResult fail(DefaultFailure why, uint32_t error = 0) { failure_ = why; win32_ = error; return DefaultPrinterResult::failed; }
  static std::string recordText(const std::wstring& previous, const std::wstring& port) {
    return "{\"v\":2,\"queue\":" + jsonQuote(utf8(printQueueName)) + ",\"port\":" + jsonQuote(utf8(port)) + ",\"previous\":" + jsonQuote(utf8(previous)) + "}";
  }
  // The default Prepare wrote down, when the record is that note: no queue was bound to it yet.
  static std::optional<std::wstring> preparedNote(const std::string& record) {
    try {
      const auto json = JsonParser::parse(record.size() > 4096 ? std::string() : record);
      if (json.get("v").number(0) != 2 || !json.get("port").string().empty() || !samePrintText(wide(json.get("queue").string()), printQueueName)) return std::nullopt;
      auto previous = wide(json.get("previous").string()); if (previous.size() > 512) previous.clear();
      return previous;
    } catch (...) { return std::nullopt; }
  }
  DefaultPrinterResult finish(bool crashed) noexcept {
    failure_ = DefaultFailure::none; win32_ = 0;
    try {
      const auto record = access_.load();
      if (!record) return fail(DefaultFailure::recordUnreadable);
      if (record->empty()) return DefaultPrinterResult::none;
      return settle(*record, crashed);
    } catch (...) { return fail(DefaultFailure::unexpected); }
  }
  DefaultPrinterResult settle(const std::string& record, bool crashed) {
    std::wstring previous, queue, port; const bool noted = preparedNote(record).has_value();
    try {
      if (record.size() > 4096) throw std::runtime_error("size");
      const auto json = JsonParser::parse(record);
      previous = wide(json.get("previous").string());
      if (json.get("v").number(0) == 1) queue = printLegacyQueueName;  // never reinterpret old records as the renamed queue
      else if (json.get("v").number(0) == 2) {
        queue = wide(json.get("queue").string()); port = wide(json.get("port").string());
        // A record of the previous label still restores the default.
        if (!(samePrintText(queue, printQueueName) || samePrintText(queue, printLegacyQueueName)) || (!noted && !printOwnedPort(port))) throw std::runtime_error("binding");
      } else throw std::runtime_error("v");
    }
    catch (...) { if (!access_.save("")) return fail(DefaultFailure::recordNotWritten); failure_ = DefaultFailure::recordUnusable; return DefaultPrinterResult::kept; }  // drop it
    if (previous.size() > 512) previous.clear();
    const auto now = access_.named();
    const auto live = [&]() -> std::optional<PrintQueueBinding> {
      auto found = access_.binding ? access_.binding(queue) : std::nullopt;
      if (found && !printRetiredBinding(queue, *found) && !(printOwnedBinding(*found) && (port.empty() || samePrintText(port, found->port)))) found.reset();
      return found;
    };
    const auto binding = samePrintText(now, queue) ? live() : std::nullopt;
    const bool ours = binding.has_value();
    const auto there = !ours && samePrintText(now, queue) ? access_.exists(queue) : std::optional<bool>(true);
    if (!there) return fail(DefaultFailure::spoolerStopped);  // record kept
    const bool vacant = now.empty() || !*there;  // no default, or only the name of the queue that is gone
    if (noted && !ours && !vacant) return access_.save("") ? DefaultPrinterResult::none : fail(DefaultFailure::recordNotWritten);  // never claimed
    auto result = crashed ? DefaultPrinterResult::recovered : DefaultPrinterResult::restored; auto why = DefaultFailure::none;
    const auto still = (ours || vacant) && !previous.empty() ? access_.exists(previous) : std::optional<bool>(true);
    if (!still) return fail(DefaultFailure::spoolerStopped);  // record kept
    if (!(ours || vacant)) why = DefaultFailure::changedSince;
    else if (previous.empty()) why = DefaultFailure::previousUnknown;
    else if (!*still) why = DefaultFailure::previousGone;
    else if (!samePrintText(now, previous)) {
      const auto current = ours ? live() : std::nullopt;
      if ((ours && (!current || !samePrintText(current->port, binding->port))) || !samePrintText(access_.named(), now)) why = DefaultFailure::changedSince;
      else if (!access_.set(previous)) { refused_ = previous; return fail(DefaultFailure::restoreRefused, access_.lastError ? access_.lastError() : 0); }  // record kept for the next start
    }
    if (!access_.save("")) return fail(DefaultFailure::recordNotWritten);
    failure_ = why; return why == DefaultFailure::none ? result : DefaultPrinterResult::kept;
  }
};

// --- Windows (runs as the session user) -----------------------------------------
inline std::filesystem::path printDefaultRecordPath() { return knownFolder(FOLDERID_LocalAppData) / L"Multitap" / L"Host" / L"print-default.state"; }
inline DWORD& lastSetError() { static thread_local DWORD error = 0; return error; }
// A printer of a print server that this user is connected to. Windows makes these ready some time after the sign-in.
// Where Windows keeps it: \\server\printer as ,,server,printer. "" for any other name.
inline std::wstring printConnectionKey(std::wstring name) {
  if (name.size() < 5 || name.rfind(L"\\\\", 0) != 0 || name[2] == L'\\' || name.find(L'\\', 3) == std::wstring::npos || name.back() == L'\\') return {};
  for (auto& ch : name) if (ch == L'\\') ch = L',';
  return L"Printers\\Connections\\" + name;
}
inline bool printUserConnection(const std::wstring& name) {
  const auto key = printConnectionKey(name); HKEY connection = nullptr;
  if (key.empty() || RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_QUERY_VALUE, &connection) != ERROR_SUCCESS) return false;
  RegCloseKey(connection); return true;
}
// Whether a printer that could not be opened is there; nullopt when nobody can say.
inline std::optional<bool> printUnopened(const std::wstring& name, DWORD error, bool spooler) {
  // Only this error says that there is none; a printer that refuses this user or whose server does not answer is there.
  if (error == ERROR_INVALID_PRINTER_NAME) return false;
  // Our own name: the queue of somebody else who uses this desktop, so this user has none.
  if (samePrintText(name, printQueueName) || samePrintText(name, printLegacyQueueName)) return error == ERROR_ACCESS_DENIED ? std::optional<bool>(false) : std::nullopt;
  return spooler ? std::optional<bool>(true) : std::nullopt;
}
inline DefaultPrinterAccess nativeDefaultPrinterAccess() {
  DefaultPrinterAccess access;
  access.current = [] {
    DWORD size = 0; GetDefaultPrinterW(nullptr, &size);
    if (!size || size > 4096) return std::wstring();
    std::wstring name(size, L'\0');
    if (!GetDefaultPrinterW(name.data(), &size) || !size) return std::wstring();
    name.resize(size - 1); return name;
  };
  access.named = [] {
    wchar_t value[1024]{}; DWORD size = sizeof(value);  // "name,driver,port"; a printer's name has no comma
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows NT\\CurrentVersion\\Windows", L"Device", RRF_RT_REG_SZ, nullptr, value, &size) != ERROR_SUCCESS) return std::wstring();
    const std::wstring device(value); return device.substr(0, device.find(L','));
  };
  access.set = [](const std::wstring& name) { const bool ok = SetDefaultPrinterW(name.c_str()) != FALSE; lastSetError() = ok ? 0 : GetLastError(); return ok; };
  access.lastError = [] { return uint32_t(lastSetError()); };
  access.exists = [](const std::wstring& name) -> std::optional<bool> {
    std::wstring copy = name; PRINTER_DEFAULTSW defaults{nullptr, nullptr, PRINTER_ACCESS_USE}; HANDLE printer = nullptr;
    if (OpenPrinterW(copy.data(), &printer, &defaults)) { ClosePrinter(printer); return true; }
    const DWORD error = GetLastError(); const auto there = printUnopened(name, error, printSpoolerProcessId() != 0);
    return there == false ? printUserConnection(name) : there;
  };
  access.binding = [](const std::wstring& name) -> std::optional<PrintQueueBinding> {
    std::wstring copy = name; PRINTER_DEFAULTSW defaults{nullptr, nullptr, PRINTER_ACCESS_USE}; HANDLE printer = nullptr;
    if (!OpenPrinterW(copy.data(), &printer, &defaults)) return std::nullopt;
    struct Close { HANDLE value; ~Close() { ClosePrinter(value); } } close{printer};
    DWORD needed = 0; GetPrinterW(printer, 2, nullptr, 0, &needed);
    if (!needed || needed > 1024 * 1024) return std::nullopt;
    std::vector<BYTE> buffer(needed);
    if (!GetPrinterW(printer, 2, buffer.data(), needed, &needed)) return std::nullopt;
    const auto* info = reinterpret_cast<const PRINTER_INFO_2W*>(buffer.data());
    if (!info->pPrinterName || !samePrintText(info->pPrinterName, name) || !info->pPortName || !info->pDriverName || (info->Attributes & PRINTER_ATTRIBUTE_NETWORK)) return std::nullopt;
    return PrintQueueBinding{info->pPortName, info->pDriverName};
  };
  access.load = []() -> std::optional<std::string> { try { return DisplayScaleRecordFile(printDefaultRecordPath()).load(); } catch (...) { return std::nullopt; } };
  access.save = [](const std::string& text) { try { return DisplayScaleRecordFile(printDefaultRecordPath()).save(text); } catch (...) { return false; } };
  return access;
}
// `MultitapHost.exe --print-default`: {"op":"prepare"|"claim"|"release"|"recover"} on stdin,
// {"code":N} on stdout.
inline int printDefaultHelper() {
  try {
    const HANDLE input = GetStdHandle(STD_INPUT_HANDLE), output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!input || input == INVALID_HANDLE_VALUE || !output || output == INVALID_HANDLE_VALUE) return 2;
    std::string bytes; char buffer[1024]; DWORD count = 0;
    while (ReadFile(input, buffer, sizeof(buffer), &count, nullptr) && count) { bytes.append(buffer, count); if (bytes.size() > 1024) return 2; }
    const auto op = JsonParser::parse(bytes).get("op").string();
    DefaultPrinterKeeper keeper(nativeDefaultPrinterAccess());
    const auto result = op == "prepare" ? keeper.prepare() : op == "claim" ? keeper.claim() : op == "release" ? keeper.release() : op == "recover" ? keeper.recover() : DefaultPrinterResult::failed;
    const auto answer = "{\"code\":" + std::to_string(uint32_t(result)) + ",\"reason\":" + std::to_string(uint32_t(keeper.failure())) + ",\"win32\":" + std::to_string(keeper.win32()) + "}\n";
    DWORD written = 0; return WriteFile(output, answer.data(), DWORD(answer.size()), &written, nullptr) && written == answer.size() ? 0 : 1;
  } catch (...) { return 1; }
}
// Service side: whether the user's default is still with our queue for a reason that passes (they are signing out, the
// service is ending, the spooler or the record is busy, their own printer is not ready). It is asked again later.
inline bool printDefaultLater(uint32_t code, uint32_t reason) noexcept {
  if (code != uint32_t(DefaultPrinterResult::failed)) return false;
  for (const auto passing : {DefaultFailure::noSession, DefaultFailure::helperFailed, DefaultFailure::helperNotStarted, DefaultFailure::recordUnreadable, DefaultFailure::restoreRefused, DefaultFailure::spoolerStopped}) if (reason == uint32_t(passing)) return true;
  return false;
}
// Service side: runs one operation as the user of `session`; the result code.
// The reason of a failure (DefaultFailure) and its Windows error are left in
// `printDefaultDetail()` of the calling thread, for the diagnostics record.
struct PrintDefaultDetail { uint32_t reason = 0, win32 = 0; };
inline PrintDefaultDetail& printDefaultDetail() { static thread_local PrintDefaultDetail detail; return detail; }
// `owner`: taken when the session's printer began. The release then also runs while the service ends (an update, a
// removal), when no other helper starts any more; it is bounded like the one that takes the drives away.
inline uint32_t runPrintDefault(DWORD session, const char* op, const service_workers::DriveCleanupPermit* owner = nullptr) noexcept {
  auto& detail = printDefaultDetail(); detail = {};
  try {
    const auto command = std::string("{\"op\":\"") + op + "\"}";
    const auto answer = owner ? drive::detail::runDriveMountHelperWithCreation(session, "{\"op\":\"release\"}", 10000, L"--print-default", owner->reserveUnmount())
                              : drive::runDriveMountHelper(session, command, 15000, L"--print-default");
    detail.reason = uint32_t(answer.get("reason").number(0)); detail.win32 = uint32_t(answer.get("win32").number(0));
    return uint32_t(answer.get("code").number(30));
  } catch (const std::exception& failure) {
    const std::string what = failure.what();
    detail.reason = uint32_t(what == "no_interactive_session" ? DefaultFailure::noSession : what == "drive_helper_failed" ? DefaultFailure::helperFailed : DefaultFailure::helperNotStarted);
    return uint32_t(DefaultPrinterResult::failed);
  } catch (...) { detail.reason = uint32_t(DefaultFailure::helperNotStarted); return uint32_t(DefaultPrinterResult::failed); }
}}  // namespace host
