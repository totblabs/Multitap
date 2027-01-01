// crash-place-v1 (crash_modules.hpp, crash_report.hpp, crash_stack.hpp). First Windows' own record of a crash: event 1000
// as this Windows and older ones write it, on a Korean Windows and with what is missing or damaged, each told once, the
// row it becomes and its way to the server, and this PC's own log read twice, by this test and by the Host. Then the way
// to the place: child processes of this program that really crash, each in another way, with the page the service gives a
// worker and without it, because nothing about their end may change. One of them lets Windows write its record, so that
// both can be laid side by side. No child shows a window.
#include "crash_stack.hpp"
#include "host_diagnostics.hpp"
#include <werapi.h>
#include <intrin.h>
#include <fstream>
#include <iostream>
#include <map>
#include <regex>
#include <stdexcept>

namespace {
using namespace host; using namespace std::chrono_literals;
int checks = 0;
void require(bool ok, const std::string& what) { ++checks; if (!ok) throw std::runtime_error(what); }
constexpr uint64_t second = 10000000ull, hour = 3600 * second, day = 24 * hour;
// How long anything may take here that ends by itself: this test runs below the priority of whatever else the PC does.
constexpr auto longest = 60s; using Clock = std::chrono::steady_clock;
const ProgramNames programs(std::begin(crashedPrograms), std::end(crashedPrograms));
std::string hex(uint64_t value) { char text[24]; sprintf_s(text, "0x%llX", static_cast<unsigned long long>(value)); return text; }

// ---- The crash itself, in the child. Nothing of it is made shorter by the compiler.
#pragma optimize("", off)
volatile int depth = 0; int* volatile nowhere = nullptr;
__declspec(noinline) void crashInner() { *nowhere = 7; ++depth; }
__declspec(noinline) void crashMiddle() { crashInner(); ++depth; }
__declspec(noinline) void crashOuter() { crashMiddle(); ++depth; }
// A function of Windows that is handed something broken.
__declspec(noinline) void crashSystem() { GetSystemTime(reinterpret_cast<SYSTEMTIME*>(uintptr_t(16))); ++depth; }
__declspec(noinline) void crashNullCall() { void (*volatile none)() = nullptr; none(); ++depth; }
__declspec(noinline) void crashWildCall() { void (*volatile wild)() = reinterpret_cast<void (*)()>(uintptr_t(0x123456789000)); wild(); ++depth; }
__declspec(noinline) void crashHeap() { void* const block = HeapAlloc(GetProcessHeap(), 0, 4000); HeapFree(GetProcessHeap(), 0, block); HeapFree(GetProcessHeap(), 0, block); ++depth; }
#pragma warning(suppress : 4717)
__declspec(noinline) void crashRecurse() { volatile char room[200]; room[0] = char(depth); ++depth; crashRecurse(); room[1] = room[0]; }
// Each one touches the middle of its room first: where the last one meets the end of the stack decides how far it reaches below.
#pragma warning(suppress : 4717)
__declspec(noinline) void crashRecurseWide() { volatile char room[3000]; room[1500] = char(depth); ++depth; crashRecurseWide(); room[1501] = room[1500]; }
__declspec(noinline) void crashWide(size_t from) { volatile char* const room = static_cast<char*>(_alloca(from + 16)); room[0] = char(depth); crashRecurseWide(); room[1] = room[0]; }
__declspec(noinline) void crashThrow() { throw std::runtime_error("nobody takes this"); }
__declspec(noinline) void crashAbort() { abort(); }
// The places to come back to are overwritten, as by a buffer that was too small.
__declspec(noinline) void crashBroken() { volatile uint64_t room[4]{}; for (int n = 4; n < 40; ++n) room[n] = 0x4141414141414141ull; *nowhere = 7; }
// The same without the check that the compiler puts into such a function.
__declspec(noinline) __declspec(safebuffers) void crashBrokenRaw() { volatile uint64_t room[4]{}; for (int n = 4; n < 40; ++n) room[n] = 0x4141414141414141ull; *nowhere = 7; }
__declspec(noinline) void crashTaken() { __try { crashOuter(); } __except (EXCEPTION_EXECUTE_HANDLER) { ++depth; } }
__declspec(noinline) void throwTaken() { try { crashThrow(); } catch (...) { ++depth; } }
#pragma optimize("", on)
LONG WINAPI filterBefore(EXCEPTION_POINTERS*) { TerminateProcess(GetCurrentProcess(), 77); return EXCEPTION_CONTINUE_SEARCH; }
DWORD WINAPI rawThrow(void*) { crashThrow(); return 0; }
int child(const std::wstring& how) {
  // Nothing of Windows' error reporting for a child that crashes on purpose; only one leaves Windows its record, without a window.
  if (how == L"reported") { SetErrorMode(SEM_FAILCRITICALERRORS); WerSetFlags(WER_FAULT_REPORTING_NO_UI); } else SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  uint64_t given = 0; DWORD read = 0; if (!ReadFile(GetStdHandle(STD_INPUT_HANDLE), &given, sizeof(given), &read, nullptr) || read != sizeof(given)) return 90;
  if (how == L"before") SetUnhandledExceptionFilter(filterBefore);
  if (given && !noteCrashesIn(given)) return 91;
  if (given) { HANDLE other = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(CrashPage), nullptr); if (!other || noteCrashesIn(reinterpret_cast<uintptr_t>(other)) || noteCrashesIn(given)) return 92; CloseHandle(other); }
  const auto elsewhere = [](auto&& what) { std::thread([&] { what(); }).join(); };
  if (how == L"taken") { crashTaken(); throwTaken(); }
  else if (how == L"exe" || how == L"before" || how == L"reported") crashOuter();
  else if (how == L"thread") elsewhere(crashOuter);
  else if (how == L"system") crashSystem();
  else if (how == L"null") crashNullCall();
  else if (how == L"wild") crashWildCall();
  else if (how == L"heap") crashHeap();
  else if (how == L"stack") crashRecurse();
  else if (how == L"stack-thread") elsewhere(crashRecurse);
  else if (how == L"stack-small") { HANDLE one = CreateThread(nullptr, 65536, [](void*) -> DWORD { crashRecurse(); return 0; }, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr); WaitForSingleObject(one, INFINITE); }
  else if (how.starts_with(L"stack-wide-")) elsewhere([&] { crashWide(size_t(how.back() - L'0') * 760); });
  else if (how == L"throw") elsewhere(crashThrow);
  else if (how == L"throw-raw") { HANDLE one = CreateThread(nullptr, 0, rawThrow, nullptr, 0, nullptr); WaitForSingleObject(one, INFINITE); }
  else if (how == L"abort") crashAbort();
  else if (how == L"fastfail") __fastfail(FAST_FAIL_STACK_COOKIE_CHECK_FAILURE);
  else if (how == L"broken") crashBroken();
  else if (how == L"broken-raw") crashBrokenRaw();
  else if (how == L"many") {
    std::atomic<int> ready{0}; std::vector<std::thread> all;
    for (int n = 0; n < 8; ++n) all.emplace_back([&] { ++ready; while (ready < 8) {} crashOuter(); });
    for (auto& one : all) one.join();
  } else if (how == L"locked") {
    // Another thread stands in the heap and in the list of loaded files, and never leaves.
    std::atomic<bool> held{false};
#pragma warning(suppress : 4191)
    const auto loader = reinterpret_cast<LONG(NTAPI*)(ULONG, ULONG*, ULONG_PTR*)>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "LdrLockLoaderLock"));
    std::thread([&] { ULONG state = 0; ULONG_PTR cookie = 0; if (!loader || loader(0, &state, &cookie) < 0 || !HeapLock(GetProcessHeap())) TerminateProcess(GetCurrentProcess(), 93); held = true; Sleep(INFINITE); }).detach();
    while (!held) Sleep(1);
    crashOuter();
  }
  return 0;
}

// ---- The service's side of such a child.
struct End { uint32_t code = 0; std::optional<CrashStack> stack; uint32_t micros = 0; uint64_t pid = 0, began = 0, ended = 0; std::vector<std::string> rows; double ms = 0; };
End run(const std::wstring& how, bool page, CrashStacksTold* told = nullptr) {
  const WorkerCrashPage crash; HANDLE input = nullptr, feed = nullptr; SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
  require(crash.page() && !crash.read() && CreatePipe(&input, &feed, &inherit, 64) && SetHandleInformation(feed, HANDLE_FLAG_INHERIT, 0), "No page or pipe for a child");
  const WinHandle reading(input); WinHandle writing(feed), job(CreateJobObjectW(nullptr, nullptr));
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{}; limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE; SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
  STARTUPINFOW startup{}; startup.cb = sizeof(startup); startup.dwFlags = STARTF_USESTDHANDLES; startup.hStdInput = input; startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
  wchar_t self[MAX_PATH]{}; GetModuleFileNameW(nullptr, self, MAX_PATH); std::wstring command = L"\"" + std::wstring(self) + L"\" --crash " + how; PROCESS_INFORMATION made{};
  require(CreateProcessW(self, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &startup, &made), "No child");
  const WinHandle process(made.hProcess), thread(made.hThread); AssignProcessToJobObject(job.value, process.value);
  const uint64_t given = page ? crash.give(process.value) : 0; require((given != 0) == page, "The page was not handed over");
  DWORD wrote = 0; require(WriteFile(feed, &given, sizeof(given), &wrote, nullptr) && ResumeThread(thread.value) != DWORD(-1), "The child was not started");
  const auto began = std::chrono::steady_clock::now();
  require(WaitForSingleObject(process.value, 60000) == WAIT_OBJECT_0, "A child that crashes (" + utf8(how) + ") did not end: the page stands at " + std::to_string(crash.page()->state));
  End end; end.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
  const auto gone = readOwnedWorkerExit(process.value, true); end.code = gone.code; end.stack = crash.read(); end.micros = crash.page()->micros; end.pid = made.dwProcessId;
  FILETIME created{}, exited{}, a{}, b{}; GetProcessTimes(process.value, &created, &exited, &a, &b); const auto value = [](const FILETIME& time) { return uint64_t(time.dwHighDateTime) << 32 | time.dwLowDateTime; }; end.began = value(created); end.ended = value(exited);
  CrashStacksTold own; workerCrashed(crash, gone.code, told ? *told : own, GetTickCount64(), [&](auto values) { end.rows.push_back(hostLogEventFields(values)); });
  return end;
}
// Whether a place lies in a function of this program: parent and child are the same file. (crashInner keeps nothing on
// the stack and calls nobody, so Windows has no entry for it: it is a few instructions long.)
bool in(const CrashFrame& frame, void (*function)()) {
  const auto at = reinterpret_cast<uint64_t>(function), base = reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr)); uint64_t image = 0;
  if (const auto* entry = RtlLookupFunctionEntry(at, &image, nullptr)) return !frame.module && frame.offset >= entry->BeginAddress && frame.offset <= entry->EndAddress;
  return !frame.module && frame.offset >= at - base && frame.offset < at - base + 32;
}
std::string shown(const End& end) {
  std::string text = "exit " + hex(end.code); if (!end.stack) return text + ", no page";
  text += ", code " + hex(end.stack->code) + ", end " + std::to_string(uint32_t(end.stack->end)) + ", left " + std::to_string(end.stack->left) + ", " + std::to_string(end.micros) + " us:";
  for (const auto& frame : end.stack->frames) text += " " + std::to_string(frame.module) + "+" + hex(frame.offset);
  return text;
}
uint32_t slowest = 0;
// The same crash with a page and without one: the end is the same.
End crash(const std::wstring& how, uint32_t code) {
  const auto plain = run(how, false), end = run(how, true);
  std::cout << "  " << utf8(how) << ": " << shown(end) << "\n";
  require(plain.code == code && !plain.stack && plain.rows.empty(), utf8(how) + ": without a page it ends with " + hex(plain.code) + ", or something was said");
  require(end.code == code, utf8(how) + ": the page changed the end to " + hex(end.code));
  slowest = std::max(slowest, end.micros); return end;
}
void crashes() {
  const auto fault = 0xC0000005u; using Frames = std::vector<CrashFrame>;
  { const auto end = run(L"none", true); require(!end.code && !end.stack && end.rows.empty(), "A worker that ended well says it crashed: " + shown(end)); }
  // What the program takes itself is no crash, and is not looked at.
  { const auto end = run(L"taken", true); require(!end.code && !end.stack, "An exception that was taken was noted: " + shown(end)); }
  for (const auto* how : {L"exe", L"thread"}) {
    const auto end = crash(how, fault); const auto& frames = end.stack ? end.stack->frames : Frames{};
    require(frames.size() >= 5 && end.stack->code == fault && end.stack->end == CrashWalkEnd::beginning && !end.stack->left && in(frames[0], crashInner) && in(frames[1], crashMiddle) && in(frames[2], crashOuter), "The way to a crash is wrong: " + shown(end));
    // A thread begins in kernel32 and ntdll.
    require(frames[frames.size() - 2].module == 4 && frames.back().module == 2, "The way does not go back to the thread's beginning: " + shown(end));
    require(end.rows.size() == (frames.size() + 3) / 4, "Not one row for every four places");
  }
  { const auto end = crash(L"system", fault); const auto& frames = end.stack ? end.stack->frames : Frames{};
    require(frames.size() >= 2 && (frames[0].module == 3 || frames[0].module == 4 || frames[0].module == 2) && std::any_of(frames.begin(), frames.end(), [](const auto& frame) { return in(frame, crashSystem); }), "A crash inside Windows does not say who called it: " + shown(end)); }
  { const auto end = crash(L"null", fault); const auto& frames = end.stack ? end.stack->frames : Frames{}; require(frames.size() >= 2 && frames[0] == CrashFrame{} && in(frames[1], crashNullCall), "A call to nowhere does not say who called: " + shown(end)); }
  { const auto end = crash(L"wild", fault); const auto& frames = end.stack ? end.stack->frames : Frames{}; require(frames.size() >= 2 && frames[0] == CrashFrame{} && in(frames[1], crashWildCall), "A call to anywhere does not say who called: " + shown(end)); }
  { const auto end = crash(L"heap", 0xC0000374); const auto& frames = end.stack ? end.stack->frames : Frames{};
    require(!frames.empty() && end.stack->code == 0xC0000374 && frames[0].module == 2 && std::any_of(frames.begin(), frames.end(), [](const auto& frame) { return in(frame, crashHeap); }), "A broken heap does not say who freed: " + shown(end)); }
  for (const auto* how : {L"stack", L"stack-thread", L"stack-small"}) {
    const auto end = crash(how, 0xC00000FD); const auto& frames = end.stack ? end.stack->frames : Frames{};
    require(frames.size() == crashFramesMost && end.stack->code == 0xC00000FD && end.stack->end == CrashWalkEnd::more && in(frames[1], crashRecurse) && in(frames.back(), crashRecurse), "A stack that is used up does not say by whom: " + shown(end));
  }
  for (const auto* how : {L"stack-wide-0", L"stack-wide-1", L"stack-wide-2", L"stack-wide-3"}) {
    const auto end = crash(how, 0xC00000FD); const auto& frames = end.stack ? end.stack->frames : Frames{};
    require(frames.size() == crashFramesMost && end.stack->end == CrashWalkEnd::more && in(frames[0], crashRecurseWide) && in(frames.back(), crashRecurseWide), "A stack that a larger function used up does not say by whom: " + shown(end));
  }
  { const auto end = crash(L"throw", 0xC0000409); const auto& frames = end.stack ? end.stack->frames : Frames{};
    require(end.stack && end.stack->code == 0xC0000409 && end.stack->left >= 5 && std::any_of(frames.begin(), frames.end(), [](const auto& frame) { return in(frame, crashThrow); }), "An exception that left its thread does not say who threw it: " + shown(end)); }
  { const auto end = crash(L"throw-raw", 0xC0000409); const auto& frames = end.stack ? end.stack->frames : Frames{};
    require(end.stack && end.stack->code == 0xE06D7363 && !frames.empty() && in(frames[0], crashThrow), "An exception that left a thread of Windows does not say who threw it: " + shown(end)); }
  { const auto end = crash(L"abort", 0xC0000409); const auto& frames = end.stack ? end.stack->frames : Frames{}; require(!frames.empty() && end.stack->code == 0xC0000409 && in(frames[0], crashAbort), "A program that ended itself does not say where: " + shown(end)); }
  // Windows ends this one at once and asks nobody: nothing is made up.
  { const auto end = crash(L"fastfail", 0xC0000409); require(!end.stack && end.rows.empty(), "A page was written where nobody is asked: " + shown(end)); }
  // Nor where the stack is broken: Windows looks for somebody to ask along the stack and does not get there. (`walk` has what happens when it does.)
  { const auto end = crash(L"broken", 0xC0000409); require(!end.stack && end.rows.empty(), "A broken stack was followed: " + shown(end)); }
  { const auto end = crash(L"broken-raw", fault); require(!end.stack && end.rows.empty(), "A broken stack was followed: " + shown(end)); }
  { const auto end = crash(L"many", fault); const auto& frames = end.stack ? end.stack->frames : Frames{}; require(frames.size() >= 5 && end.stack->end == CrashWalkEnd::beginning && in(frames[0], crashInner) && in(frames[2], crashOuter), "Eight crashes at once left half a page: " + shown(end)); }
  // The failing thread waits for no lock that another one holds: with one it would never end.
  { const auto end = crash(L"locked", fault); const auto& frames = end.stack ? end.stack->frames : Frames{}; require(frames.size() >= 5 && in(frames[0], crashInner), "A crash beside a held lock: " + shown(end)); }
  // A filter that was there before is still asked.
  { const auto end = crash(L"before", 77); require(end.stack && in(end.stack->frames[0], crashInner), "The filter before was asked too early: " + shown(end)); }
  require(slowest < 5000000, "A crash took " + std::to_string(slowest) + " us to note");
}
// Windows writes its record as before, and both name the same place.
void reported() {
  const WinHandle setting([] { HKEY key = nullptr; RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\Windows Error Reporting", 0, KEY_QUERY_VALUE, &key); DWORD off = 0, size = sizeof(off); const bool disabled = key && !RegQueryValueExW(key, L"Disabled", nullptr, nullptr, reinterpret_cast<BYTE*>(&off), &size) && off; if (key) RegCloseKey(key); return disabled ? CreateEventW(nullptr, TRUE, TRUE, nullptr) : nullptr; }());
  if (setting.value) { std::cout << "{\"case\":\"reported\",\"skipped\":\"Windows error reporting is off on this PC\"}\n"; return; }
  wchar_t self[MAX_PATH]{}; GetModuleFileNameW(nullptr, self, MAX_PATH); const ProgramNames name{std::filesystem::path(self).filename().wstring()};
  WaitForSingleObject(programCrashAsked(), 0);
  const auto end = run(L"reported", true); require(end.code == 0xC0000005 && end.stack && in(end.stack->frames[0], crashInner), "With Windows' error reporting the end changed: " + shown(end));
  require(WaitForSingleObject(programCrashAsked(), 0) == WAIT_OBJECT_0, "A worker's crash does not ask for Windows' record");
  std::optional<ProgramCrash> mine; const auto began = std::chrono::steady_clock::now(); const auto ms = [&] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count(); };
  while (!mine && ms() < 60000) {
    const auto log = readProgramCrashes(name); if (!log) { Sleep(250); continue; }
    for (const auto& one : *log) if (one.started == end.began) { require(!mine, "One crash is two in the log"); mine = one; }
    if (!mine) Sleep(250);
  }
  require(mine.has_value(), "Windows did not write the crash down"); const auto late = ms();
  require(mine->code == 0xC0000005 && mine->program == 1 && !mine->module && mine->offset == std::optional(end.stack->frames[0].offset) && !mine->unloaded && !mine->build && mine->written >= end.began && mine->written <= serviceRunUtcNow(),
    "Windows' record and the page name different places: " + hex(mine->offset.value_or(0)) + ", " + shown(end));
  std::cout << "{\"case\":\"reported\",\"offset\":\"" << hex(*mine->offset) << "\",\"recordAfterEndMs\":" << int(late) << "}\n";
}

// ---- Windows' record.
// An event as Windows shows it (wevtutil, the Event Viewer's XML page): its fields in order, as EvtRender gives them.
std::vector<std::wstring> fieldsOf(const std::wstring& xml) {
  std::vector<std::wstring> fields; const auto from = xml.find(L"<EventData>"), to = xml.find(L"</EventData>");
  const std::wstring data = from == std::wstring::npos ? L"" : xml.substr(from, to - from); const std::wregex one(L"<Data(?: Name='[^']*')?(?:/>|>([^<]*)</Data>)");
  for (std::wsregex_iterator it(data.begin(), data.end(), one), none; it != none; ++it) {
    std::wstring text = (*it)[1].str(); for (const auto& [name, letter] : {std::pair{L"&lt;", L"<"}, {L"&gt;", L">"}, {L"&quot;", L"\""}, {L"&apos;", L"'"}, {L"&amp;", L"&"}}) for (size_t at = 0; (at = text.find(name, at)) != std::wstring::npos; ++at) text.replace(at, wcslen(name), letter);
    fields.push_back(text);
  }
  return fields;
}
const std::wstring head = L"<Event xmlns='http://schemas.microsoft.com/win/2004/08/events/event'><System><Provider Name='Application Error'/><EventID Qualifiers='0'>1000</EventID><TimeCreated SystemTime='2027-01-01T09:49:12.1234567Z'/><Channel>Application</Channel></System><EventData>";
// A crash of a worker of Host 1.1.123 inside ntdll, as Windows 11 24H2 writes it ...
const std::wstring named = head + L"<Data Name='AppName'>MultitapHost.exe</Data><Data Name='AppVersion'>1.1.123.0</Data><Data Name='AppTimeStamp'>6b35d001</Data><Data Name='ModuleName'>ntdll.dll</Data><Data Name='ModuleVersion'>10.0.26100.10248</Data><Data Name='ModuleTimeStamp'>363d4cb0</Data>"
  L"<Data Name='ExceptionCode'>c0000005</Data><Data Name='FaultingOffset'>0000000000053f1b</Data><Data Name='ProcessId'>0xf48</Data><Data Name='ProcessCreationTime'>0x1dd9d0000000000</Data><Data Name='AppPath'>C:\\Program Files\\Multitap Host\\MultitapHost.exe</Data><Data Name='ModulePath'>C:\\WINDOWS\\SYSTEM32\\ntdll.dll</Data>"
  L"<Data Name='IntegratorReportId'>0898efcc-8dc9-4d73-861c-0795e343c025</Data><Data Name='PackageFullName'></Data><Data Name='PackageRelativeAppId'></Data></EventData></Event>";
// ... and as Windows 10 and the older Windows 11 do: without names, and some numbers without 0x.
const std::wstring bare = head + L"<Data>MultitapHost.exe</Data><Data>1.1.123.0</Data><Data>6b35d001</Data><Data>ntdll.dll</Data><Data>10.0.26100.10248</Data><Data>363d4cb0</Data><Data>c0000005</Data><Data>0000000000053f1b</Data><Data>f48</Data><Data>01dd9d0000000000</Data>"
  L"<Data>C:\\Program Files\\Multitap Host\\MultitapHost.exe</Data><Data>C:\\WINDOWS\\SYSTEM32\\ntdll.dll</Data><Data>0898efcc-8dc9-4d73-861c-0795e343c025</Data><Data/><Data/></EventData></Event>";
constexpr uint64_t started = 0x1dd9d0000000000ull, written = started + 91 * second;
std::wstring with(std::wstring xml, const std::wstring& from, const std::wstring& to) { const auto at = xml.find(from); require(at != std::wstring::npos, "The event has no " + utf8(from)); return xml.replace(at, from.size(), to); }
std::string rowOf(const ProgramCrash& crash, uint64_t now) { std::string row; emitProgramCrash(crash, now, [&](auto values) { row = hostLogEventFields(values); }); return row; }

void modules() {
  // The numbers are in the records of every Host there ever was: these places stay.
  const std::vector<std::wstring> first{L"multitaphost.exe", L"ntdll.dll", L"kernelbase.dll", L"KERNEL32.DLL", L"ucrtbase.dll", L"MSVCP140.dll", L"VCRUNTIME140.dll", L"VCRUNTIME140_1.dll", L"combase.dll", L"d3d11.dll", L"dxgi.dll", L"amfrt64.dll", L"atidxx64.dll", L"amdxx64.dll",
    L"nvwgf2umx.dll", L"nvEncodeAPI64.dll", L"igd10iumd64.dll", L"AUDIOSES.DLL", L"MMDevAPI.DLL", L"MFPlat.DLL", L"MF.dll", L"mfcore.dll", L"graphicscapture.dll", L"win32u.dll", L"USER32.dll", L"RPCRT4.dll", L"WS2_32.dll"};
  const auto of = [](const std::wstring& name) { return crashModule(name.c_str(), name.size()); };
  for (size_t n = 0; n < first.size(); ++n) require(of(first[n]) == n + 1, "A file has another number than its records: " + utf8(first[n]));
  require(std::size(crashModules) == 108, "The list has " + std::to_string(std::size(crashModules)) + " names: a new one goes to its end, and to this check");
  std::set<std::wstring> all; for (uint32_t n = 0; n < std::size(crashModules); ++n) { const std::wstring name = crashModules[n]; require(all.insert(name).second && (name.back() == L'*' || of(name) == n + 1), "A name is in the list twice: " + utf8(name)); }
  // A family takes what has no place of its own, wherever that stands in the list.
  const auto family = [&](const wchar_t* name) { const auto n = of(name); return n ? std::wstring(crashModules[n - 1]) : L""; };
  require(family(L"nvwgf2umx_cfg.dll") == L"nv*" && family(L"nvcuda.dll") == L"nvcuda.dll" && family(L"amdenc64.dll") == L"amd*" && family(L"igc64.dll") == L"ig*" && family(L"d3d11on12.dll") == L"d3d*" && family(L"msvcp140_1.dll") == L"msvcp140*" && family(L"mfksproxy.dll") == L"mf*", "A file is in the wrong family");
  require(!of(L"") && !of(L"another.dll") && !of(L"ntdll") && !of(L"ntdll.dll.mui") && !of(L"xntdll.dll") && !of(L"n"), "A file that is none of them got a number");
  for (uint32_t n = 0; n <= std::size(crashModules); ++n) { const std::wstring name = n ? crashModules[n - 1] : L""; require(crashModuleIsRuntime(n) == (name == L"ntdll.dll" || name == L"KERNELBASE.dll" || name == L"kernel32.dll" || name == L"ucrtbase.dll" || name.starts_with(L"msvcp140") || name.starts_with(L"vcruntime140")), "What is the C++ runtime and what is not: " + utf8(name)); }
}
void fields() {
  const auto crash = programCrashOf(written, fieldsOf(named), programs);
  require(crash && crash->program == 1 && crash->module == 2 && crash->code == 0xC0000005 && crash->offset == 0x53f1bu && crash->build == 2610010248u && crash->version == 1001123u && crash->started == started && crash->written == written && !crash->unloaded, "A crash is not what its event says");
  const auto older = programCrashOf(written, fieldsOf(bare), programs); require(older && older->id == crash->id && rowOf(*older, written) == rowOf(*crash, written), "An older Windows writes another crash");
  // A Korean Windows: the message is Korean and the fields are the same. A folder's name may be anything.
  const auto korean = with(with(with(named, L"C:\\Program Files\\Multitap Host\\", L"C:\\\xD504\xB85C\xADF8\xB7A8 &amp; \xD30C\xC77C\\"), L"</Event>", L"<RenderingInfo Culture='ko-KR'><Message>\xC624\xB958 \xC788\xB294 \xC751\xC6A9 \xD504\xB85C\xADF8\xB7A8 \xC774\xB984: MultitapHost.exe, \xBC84\xC804: 9.9.9.0</Message><Level>\xC624\xB958</Level></RenderingInfo></Event>"), L"ntdll.dll", L"NTDLL.DLL");
  const auto local = programCrashOf(written, fieldsOf(korean), programs); require(local && rowOf(*local, written) == rowOf(*crash, written), "A Korean Windows writes another crash");
  const auto event = [&](const std::wstring& from, const std::wstring& to) { return programCrashOf(written, fieldsOf(with(named, from, to)), programs); };
  // The process and when it began are numbers on newer Windows, and read like the texts of older ones.
  { const auto text = [](DWORD type, auto&& set) { EVT_VARIANT value{}; value.Type = type; set(value); return eventText(value); };
    require(text(EvtVarTypeString, [](auto& value) { value.StringVal = L"ntdll.dll"; }) == L"ntdll.dll" && text(EvtVarTypeString, [](auto&) {}).empty() && text(EvtVarTypeNull, [](auto&) {}).empty(), "A text is read wrong");
    for (const DWORD type : {EvtVarTypeUInt32, EvtVarTypeHexInt32}) require(crashNumber(text(type, [](auto& value) { value.UInt64Val = 0x1111111100000f48; })) == 0xf48u, "A process is read wrong");
    for (const DWORD type : {EvtVarTypeUInt64, EvtVarTypeHexInt64}) require(crashNumber(text(type, [](auto& value) { value.UInt64Val = 0x1dd99d962d38c57; })) == 0x1dd99d962d38c57ull, "A start is read wrong"); }
  // Other programs, and events that are none.
  require(!event(L">MultitapHost.exe<", L">Multitap.exe<") && !event(L">MultitapHost.exe<", L">explorer.exe<") && !event(L">MultitapHost.exe<", L"><"), "Another program's crash was taken for the Host's");
  require(event(L">MultitapHost.exe<", L">multitaphostsettings.EXE<")->program == 2 && event(L">MultitapHost.exe<", L">MultitapHostTool.exe<")->program == 3 && event(L">MultitapHost.exe<", L">MultitapDisplay.exe<")->program == 4, "A program has another number than its records");
  require(!event(L">c0000005<", L">0<") && !event(L">c0000005<", L"><") && !event(L">c0000005<", L">c000000x<") && !event(L">c0000005<", L">1c0000005<") && !programCrashOf(0, fieldsOf(named), programs) && !programCrashOf(written, {}, programs), "An event without its code was told");
  { auto few = fieldsOf(named); few.resize(9); require(!programCrashOf(written, few, programs), "Half an event was told"); few = fieldsOf(named); few.resize(10); require(programCrashOf(written, few, programs).has_value(), "The fields behind the tenth are needed"); }
  // Without a file the offset is an address of a process that is gone.
  { const auto lost = programCrashOf(written, fieldsOf(with(with(with(named, L">ntdll.dll<", L">unknown<"), L">10.0.26100.10248<", L">0.0.0.0<"), L">0000000000053f1b<", L">00007fff7d3223de<")), programs); require(lost && !lost->module && !lost->offset && !lost->build, "An unknown file has an offset"); }
  { const auto near0 = event(L">ntdll.dll<", L">unknown<"); require(near0 && !near0->offset && !near0->build, "An unknown file has an offset that happens to be small"); }
  { const auto gone = event(L">ntdll.dll<", L">atidxx64.dll_unloaded<"); require(gone && gone->module == 13 && gone->unloaded && gone->offset == 0x53f1bu, "A file that was unloaded lost its name"); }
  { const auto own = programCrashOf(written, fieldsOf(with(with(named, L">ntdll.dll<", L">MultitapHost.exe<"), L">10.0.26100.10248<", L">1.1.123.0<")), programs); require(own && own->module == 1 && !own->build && own->version == 1001123u, "The program's own version stands there twice"); }
  // Versions that are none, and numbers too large for a record.
  for (const auto* wrong : {L"><", L">0.0.0.0<", L">1.1.123<", L">1.1.123.0 beta<", L">1.1000.1.0<", L">text<"}) { const auto one = event(L">1.1.123.0<", wrong); require(one && !one->version, "A version was made up: " + utf8(wrong)); }
  for (const auto* wrong : {L"><", L">0.0.0.0<", L">10.0.50000.1<", L">1.2.3.100000<"}) { const auto one = event(L">10.0.26100.10248<", wrong); require(one && !one->build, "A build was made up: " + utf8(wrong)); }
  require(!event(L">0000000000053f1b<", L">0000000100000000<")->offset && !event(L">0000000000053f1b<", L"><")->offset && event(L">0000000000053f1b<", L">00000000ffffffff<")->offset == 0xffffffffu, "An offset was cut short");
  // A process that began after its crash, or has no beginning: how long it ran is not known.
  require(!event(L">0x1dd9d0000000000<", L">0x1dd9e0000000000<")->started && !event(L">0x1dd9d0000000000<", L"><")->started, "A process ran for less than nothing");
  // The same crash is the same number, another one another.
  std::set<uint64_t> ids{crash->id}; for (const auto& other : {event(L"0xf48", L"0xf4c"), event(L"53f1b", L"53f1c"), event(L"c0000005", L"c0000409"), event(L"0x1dd9d0000000000", L"0x1dd9cffffffffff"), programCrashOf(written + 1, fieldsOf(named), programs)}) require(other && ids.insert(other->id).second, "Two crashes are one");
}
void record() {
  const auto crash = *programCrashOf(written, fieldsOf(named), programs);
  const auto utc = std::to_string(int64_t(written / second) - 11644473600ll);
  require(rowOf(crash, written + 600 * second) == "{\"action\":314,\"stage\":1,\"format\":1,\"cause\":2,\"moduleOffset\":343835,\"moduleBuild\":2610010248,\"win32\":3221225477,\"hostVersion\":1001123,\"runSeconds\":91,\"reportUtc\":" + utc + ",\"reportAgeSeconds\":600,\"ok\":false}", "The Host's log keeps " + rowOf(crash, written + 600 * second));
  // What is not known is not there, and a clock that was set back is no age.
  ProgramCrash little; little.written = written; little.program = 2; little.code = 0xC0000409; little.unloaded = true;
  require(rowOf(little, written - second) == "{\"action\":314,\"stage\":1,\"format\":2,\"cause\":0,\"missing\":1,\"win32\":3221226505,\"reportUtc\":" + utc + ",\"ok\":false}", "What is not known was recorded: " + rowOf(little, written - second));
}
// One Host: a log and a list in memory.
struct Host {
  std::vector<ProgramCrash> log; bool registered = true, readable = true, journal = true; std::vector<uint32_t> rows, left; std::optional<ToldIds> saved; std::optional<ToldOnceWatch<ProgramCrash, ProgramCrash>> watch;
  Host() { start(); }
  void start() { watch.emplace(ProgramCrashAccess{[this] { return registered; }, [this](const ToldStopping&) { limitCrashPlaces(log); return readable ? std::optional(log) : std::nullopt; }, programCrashAccess().read, [this](const ProgramCrash& crash) { rows.push_back(*crash.offset); left.push_back(crash.left); return journal; }, [this] { return saved; }, [this](const ToldIds& told) { saved = told; }, programCrashAccess().quiet}); }
  void crash(uint32_t offset, uint64_t age) { wchar_t text[20]; swprintf_s(text, L"%016x", offset); log.push_back(*programCrashOf(serviceRunUtcNow() - age, fieldsOf(with(named, L"0000000000053f1b", text)), programs)); std::sort(log.begin(), log.end(), [](const auto& a, const auto& b) { return a.written > b.written; }); }
  std::vector<uint32_t> look() { rows.clear(); left.clear(); last = watch->look([] { return false; }); return rows; }
  bool last = false;
};
// Three of an hour at one place, and the next one that is told says how many were not.
void limits() {
  const auto base = *programCrashOf(written, fieldsOf(named), programs); const uint64_t start = written / hour * hour; std::vector<ProgramCrash> crashes;
  const auto add = [&](uint64_t minute, auto&& change) { auto one = base; one.written = start + minute * 60 * second; change(one); crashes.insert(crashes.begin(), one); }; const auto same = [](ProgramCrash&) {};
  const auto marks = [&] { limitCrashPlaces(crashes); std::string text; for (auto one = crashes.rbegin(); one != crashes.rend(); ++one) text += one->quiet ? "-" : std::to_string(one->left); return text; };
  for (const uint64_t minute : {0, 1, 2, 3, 59}) add(minute, same); require(marks() == "000--", "Five crashes in an hour are " + marks());
  for (const uint64_t minute : {60, 61, 119, 119}) add(minute, same); require(marks() == "000--200-", "The next hour begins with " + marks());
  for (const uint64_t minute : {180, 300}) add(minute, same); require(marks() == "000--200-10" && marks() == marks(), "Later hours are " + marks());
  // Any other program, file, place or code is another crash, and so is one without a place.
  crashes.clear(); for (const uint64_t minute : {0, 1, 2}) add(minute, same);
  add(3, [](auto& one) { one.program = 2; }); add(4, [](auto& one) { one.module = 1; }); add(5, [](auto& one) { one.code = 0xC0000409; }); add(6, [](auto& one) { ++*one.offset; }); add(7, [](auto& one) { one.offset.reset(); }); add(8, same);
  require(marks() == "00000000-", "Other crashes were taken for the same: " + marks());
  // What was worked out once does not stay when the crashes are others.
  crashes.erase(crashes.begin() + 1, crashes.end()); require(marks() == "0", "A mark stayed");
  auto told = base; told.left = 37; require(rowOf(told, written + 600 * second) == std::regex_replace(rowOf(base, written + 600 * second), std::regex(",\"ok\""), ",\"dropped\":37,\"ok\""), "The row says " + rowOf(told, written + 600 * second));
}
void once() {
  using Rows = std::vector<uint32_t>;
  // A Host that is new to this tells the crash of the evening before, once, and not again after a start or an update.
  Host host; host.crash(7, day / 2); host.crash(8, 31 * day); require(host.look() == Rows{7} && host.last && host.look().empty(), "A crash before the update was not told once"); host.start(); require(host.look().empty(), "A new start told it again");
  host.crash(9, 2 * second); require(host.look() == Rows{9} && host.look().empty(), "A new crash was not told once");
  // The same place twice is two crashes.
  host.crash(11, 5 * second); host.crash(11, 4 * second); require(host.look() == Rows{11, 11} && host.look().empty(), "Two crashes at one place were not told once each");
  // The row is on the disk before it is remembered.
  host.crash(10, second); host.journal = false; host.look(); host.start(); host.journal = true; require(host.look() == Rows{10} && host.look().empty(), "A row the journal lost was not told again");
  // A log that cannot be read now, or not to its end, forgets nothing.
  host.readable = false; require(host.look().empty() && !host.last, "A log that cannot be read was taken for an empty one"); host.readable = true; require(host.look().empty() && host.last, "... and made the Host repeat itself");
  { Host other; other.registered = false; other.crash(1, day); require(other.look().empty() && !other.last && !other.saved, "A Host without a registration told something"); other.registered = true; require(other.look() == Rows{1}, "... and nothing afterwards"); }
  { Host many; for (unsigned n = 1; n <= 14; ++n) many.crash(n, n * 3600 * second); require(many.look() == Rows{1, 2, 3, 4, 5, 6, 7, 8, 9, 10} && many.look().empty(), "A first look told more than the ten newest"); }
  // A worker that crashes again and again in one place, all in the last full hour, and another crash among them: three rows and the
  // other one. What gets no row takes no place among the ten of a look, and is not told by a new start either.
  const auto into = serviceRunUtcNow() % hour; const auto loop = [&](Host& one, unsigned times) { for (unsigned n = 0; n < times; ++n) one.crash(5, into + (50 - n) * 60 * second); one.crash(6, into + 30 * 60 * second); };
  { Host first; loop(first, 40); const bool well = first.look() == Rows{6, 5, 5, 5} && first.left == Rows{0, 0, 0, 0} && first.saved->size() == 41; require(well, "A first look at one crash after another told " + std::to_string(first.rows.size()) + " of them"); first.start(); require(first.look().empty(), "What had no row got one after a new start"); }
  { Host later; later.crash(1, 2 * day); later.look(); for (unsigned n = 0; n < 13; ++n) later.crash(4, into + (50 - n) * 60 * second); require(later.look() == Rows{4, 4, 4}, "Ten that get no row took the places of the others"); }
  { Host later; later.crash(1, 2 * day); later.look(); loop(later, 40); require(later.look() == Rows{6, 5, 5, 5} && later.look().empty() && later.saved->size() == 42, "One crash after another was not told as it should be");
    later.crash(5, 0); const bool well = later.look() == Rows{5} && later.left == Rows{37}; require(well, "The next hour does not say how many were left out: " + std::to_string(later.left.empty() ? 0 : later.left[0])); }
  // The real journal: on the disk when it is called told.
  std::vector<std::string> disk; operationalLogEnabled = true; hostLogWriter().start([&](const std::string& line) { std::this_thread::sleep_for(20ms); disk.push_back(line); return true; });
  const bool told = programCrashAccess().tell(host.log.front()); const auto there = disk.size(); hostLogWriter().stop(); operationalLogEnabled = false;
  require(told && there == 1 && disk[0].find("\"action\":314,\"stage\":1,\"format\":1,\"cause\":2,\"moduleOffset\":10,") != std::string::npos, "The row was not on the disk when it was called told: " + (disk.empty() ? "nothing" : disk[0]));
}
void journey() {
  // A first look and two crashed workers, then a minute of ordinary rows: every row gets to the server, unchanged.
  Json history; auto& events = history.value.emplace<Json::Array>(); std::set<std::string> sent, arrived;
  const auto add = [&](const std::string& values) { events.push_back(JsonParser::parse("{\"time\":\"2027-01-01T10:00:00.000Z\",\"event\":\"hostAction\",\"values\":" + values + "}")); if (values.find("\"action\":314") != std::string::npos) sent.insert(safeHostLogRecord(events.back())); };
  const auto crash = *programCrashOf(written, fieldsOf(named), programs);
  for (unsigned n = 0; n < 10; ++n) { auto one = crash; one.offset = 0x1000 + n; add(rowOf(one, written + n * day)); }
  CrashStack stack{0xC0000005, 0, CrashWalkEnd::beginning, {}}; for (uint32_t n = 0; n < 11; ++n) stack.frames.push_back({n % 3, 0xfffff000u + n});
  const auto rows = [&] { emitCrashStack(stack, [&](auto values) { add(hostLogEventFields(values)); }); }; rows(); stack.code = 0xC0000374; rows();
  require(sent.size() == 16, "A row is missing, or two are the same: " + std::to_string(sent.size()));
  for (unsigned n = 0; n < 40; ++n) add("{\"action\":218,\"ok\":true,\"changed\":true,\"stage\":" + std::to_string(n) + "}");
  HostDiagnosticDelivery delivery; int reports = 0; bool more = true;
  for (; more && reports < 30; ++reports) {
    const auto report = buildHostDiagnosticReport(DisplayState{}, false, false, false, "", Json{}, history, true, 0, {}, {}, {}, &delivery); require(report.size() <= 6144, "A report is too long");
    const auto value = JsonParser::parse(report); for (const auto& one : std::get<Json::Array>(value.get("events").value)) if (one.get("values").get("action").number() == 314) arrived.insert(safeHostLogRecord(one));
    more = delivery.acknowledged(true);
  }
  require(arrived == sent && reports < 30, "Only " + std::to_string(arrived.size()) + " of " + std::to_string(sent.size()) + " rows got to the server");
}
// One reporter, the moments it looked at, and the question somebody puts to it.
struct Looks {
  using Wait = std::chrono::milliseconds;
  const WinHandle asked{CreateEventW(nullptr, FALSE, FALSE, nullptr)}; const Clock::time_point began = Clock::now(); std::mutex mutex; std::vector<Clock::time_point> at; std::optional<ToldOnceReporter<ProgramCrash, ProgramCrash>> one;
  Looks(Wait first, Wait every, std::vector<Wait> after = {}, bool registered = true, std::function<std::optional<std::vector<ProgramCrash>>(const ToldStopping&)> files = {}) {
    ProgramCrashAccess access; access.registered = [this, registered] { std::lock_guard lock(mutex); at.push_back(Clock::now()); return registered; }; access.load = [] { return std::optional(ToldIds{}); }; access.save = [](const ToldIds&) {};
    access.files = files ? std::move(files) : [](const ToldStopping&) { return std::optional(std::vector<ProgramCrash>{}); };
    one.emplace(std::move(access), first, every, asked.value, std::move(after));
  }
  void ask() const { SetEvent(asked.value); }
  size_t count() { std::lock_guard lock(mutex); return at.size(); }
  bool wait(size_t looks) { const auto end = Clock::now() + longest; while (count() < looks && Clock::now() < end) Sleep(5); return count() >= looks; }
  // Milliseconds before look `n`, since the one before it or the beginning.
  int64_t before(size_t n) { std::lock_guard lock(mutex); return std::chrono::duration_cast<Wait>(at.at(n) - (n ? at[n - 1] : began)).count(); }
  // How many it were, a moment later.
  size_t still() { Sleep(300); return count(); }
};
void reporter() {
  // (A clock of 16 ms: a wait may seem a little shorter than it was.) A crash long before the first look: a look soon, another one later, and then the usual wait.
  { Looks looks(10min, 10min, {100ms, 200ms}); looks.ask(); const bool well = looks.wait(2) && looks.before(0) >= 70 && looks.before(1) >= 160 && looks.still() == 2; require(well, "After a crash it looked " + std::to_string(looks.count()) + " times"); }
  // Crashes one after another neither put the look off nor have the log read for each of them.
  { Looks looks(10min, 10min, {100ms, 500ms}); const auto end = Clock::now() + longest; while (looks.count() < 3 && Clock::now() < end) { looks.ask(); Sleep(25); }
    require(looks.count() >= 3, "Crash after crash kept it from looking"); require(looks.before(1) >= 450 && looks.before(2) >= 70, "Crash after crash made it look after " + std::to_string(looks.before(1)) + " and " + std::to_string(looks.before(2)) + " ms"); }
  // One that comes between the looks after another has all the looks after it too.
  { Looks looks(10min, 10min, {100ms, 300ms}); looks.ask(); require(looks.wait(1), "Nobody looked after a crash"); looks.ask(); const bool well = looks.wait(4) && looks.still() == 4; require(well, "The second of two crashes was followed by " + std::to_string(looks.count()) + " looks"); }
  // ... nor the first look of the start, and nobody has to ask for that.
  { Looks looks(300ms, 10min, {10min}); looks.ask(); const bool well = looks.wait(1) && looks.before(0) >= 260 && looks.still() == 1; require(well, "A question put the first look off: " + std::to_string(looks.count()) + " looks"); }
  // A service that stops does not wait for anything ...
  { Looks looks(10min, 10min, {10min}); looks.ask(); Sleep(50); const auto from = Clock::now(); looks.one.reset(); require(!looks.count() && Clock::now() - from < longest, "A service that stops waited for a look"); }
  // ... not even for a log that is read just then.
  { std::atomic<bool> reading{false}, heard{false}; const auto slow = [&](const ToldStopping& stopping) { reading = true; for (const auto end = Clock::now() + longest; !heard && Clock::now() < end; Sleep(5)) heard = stopping(); return std::optional<std::vector<ProgramCrash>>{}; };
    Looks looks(1ms, 10min, {}, true, slow); require(looks.wait(1), "Nobody looked at the start"); for (const auto end = Clock::now() + longest; !reading && Clock::now() < end;) Sleep(5); looks.one.reset(); require(reading && heard, "A service that stops waited until the log was read"); }
  // A Host that was not registered yet is asked again sooner than one that looked (ten minutes, or `every` when that is less).
  { Looks looks(1ms, 40ms, {}, false); require(looks.wait(3), "A look that could not be made was the last one"); }
}
// Steps back through stacks that are none, in this process: each ends where it is broken, and nothing is made up.
void walk() {
  alignas(16) static uint64_t fake[64]{}; const auto here = reinterpret_cast<uint64_t>(&crashMiddle); const auto stack = reinterpret_cast<uint64_t>(_AddressOfReturnAddress()) & ~15ull;
  const auto go = [&](uint64_t rip, uint64_t rsp) { RtlCaptureContext(&crashNote.context); crashNote.context.Rip = rip; crashNote.context.Rsp = rsp; CrashPage page{}; walkCrash(page, false, false); return page; };
  const auto ends = [&](const char* what, const CrashPage& page, uint32_t count) { require(page.end == uint32_t(CrashWalkEnd::broken) && page.count == count, std::string("A stack that is broken (") + what + ") gave " + std::to_string(page.count) + " places, end " + std::to_string(page.end)); };
  ends("it lies elsewhere", go(here, reinterpret_cast<uint64_t>(fake)), 1); ends("nowhere", go(here, 0), 1); ends("at the end of everything", go(here, ~7ull), 1); ends("between two places", go(here, stack + 4), 1);
  { void* low = nullptr; for (uint64_t at = 0x10000000; !low && at < 0x70000000; at += 0x1000000) low = VirtualAlloc(reinterpret_cast<void*>(at), 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    require(low && low < &low, "No memory below this stack"); ends("it lies below", go(here, reinterpret_cast<uint64_t>(low) + 64), 1); VirtualFree(low, 0, MEM_RELEASE); }
  // A place to come back to that is no code of a file.
  { alignas(16) uint64_t room[32]; for (auto& one : room) one = 0x4141414141414141ull; ends("overwritten", go(1, reinterpret_cast<uint64_t>(room)), 1); }
  // One that cannot be read at all: the lowest pages of this thread's stack are not there yet.
  { const auto limit = reinterpret_cast<uint64_t>(reinterpret_cast<const NT_TIB*>(NtCurrentTeb())->StackLimit); ends("not there", go(1, limit - 32768), 1); }
}
void page() {
  // What a worker may have written: nothing but numbers that can be true comes out.
  const auto read = [](auto&& change) { CrashPage page{}; page.state = 2; page.code = 0xC0000005; page.count = 2; page.end = 0; page.frames[0] = {2, 7}; page.frames[1] = {1, 9}; change(page); return crashStackOf(page); };
  const auto good = read([](CrashPage&) {}); require(good && good->frames == std::vector<CrashFrame>{{2, 7}, {1, 9}} && good->end == CrashWalkEnd::beginning && good->code == 0xC0000005, "A page cannot be read");
  require(!read([](CrashPage& page) { page.state = 0; }) && !read([](CrashPage& page) { page.state = 3; }) && !read([](CrashPage& page) { page.state = -1; }) && !read([](CrashPage& page) { page.code = 0; }) && !read([](CrashPage& page) { page.count = 0; }) && !read([](CrashPage& page) { page.count = 13; }) && !read([](CrashPage& page) { page.count = UINT32_MAX; }) && !read([](CrashPage& page) { page.end = 3; }), "A page that says nothing true was believed");
  const auto half = read([](CrashPage& page) { page.state = 1; }); require(half && half->end == CrashWalkEnd::broken && half->frames.size() == 2, "A page that was not finished lost what it has, or calls itself whole");
  require(read([](CrashPage& page) { page.frames[0].module = 109; })->frames[0] == CrashFrame{0, 7} && read([](CrashPage& page) { page.frames[0].module = 106; })->frames[0].module == 106, "A file that is not in the list got through");
  // The rows: four places each, in order.
  CrashStack stack{0xC0000409, 9, CrashWalkEnd::more, {{1, 10}, {2, 11}, {0, 12}, {0, 0}, {5, 14}}}; std::vector<std::string> rows; emitCrashStack(stack, [&](auto values) { rows.push_back(hostLogEventFields(values)); });
  require(rows.size() == 2 && rows[0] == "{\"action\":314,\"stage\":2,\"win32\":3221226505,\"cause\":1,\"items\":5,\"dropped\":9,\"frame\":0,\"module1\":1,\"offset1\":10,\"module2\":2,\"offset2\":11,\"module3\":0,\"offset3\":12,\"module4\":0,\"offset4\":0,\"ok\":false}" &&
    rows[1] == "{\"action\":314,\"stage\":2,\"win32\":3221226505,\"cause\":1,\"items\":5,\"dropped\":9,\"frame\":4,\"module1\":5,\"offset1\":14,\"ok\":false}", "The rows of a way are " + (rows.empty() ? "none" : rows[0] + " " + rows.back()));
  // The same way again is said once an hour, another one at once.
  CrashStacksTold told; auto other = stack; other.frames[0].offset = 99; require(told.news(stack, 1000) && !told.news(stack, 2000) && told.news(other, 2000) && !told.news(stack, 3600999) && told.news(stack, 3601000) && !told.news(other, 3601000), "The same crash again and again fills the record");
  for (uint32_t n = 0; n < 100; ++n) { other.frames[0].offset = 1000 + n; require(told.news(other, 3602000), "A new crash was not told"); } require(told.news(stack, 3603000), "The list of what was said grows for ever");
  // A number that is no page of the service changes nothing and closes nothing.
  const WinHandle event(CreateEventW(nullptr, TRUE, FALSE, nullptr)), only(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 64, nullptr)); DWORD flags = 0; HANDLE looking = nullptr; DuplicateHandle(GetCurrentProcess(), only.value, GetCurrentProcess(), &looking, FILE_MAP_READ, FALSE, 0); const WinHandle readOnly(looking);
  const auto before = SetUnhandledExceptionFilter(filterBefore); const auto number = [](HANDLE handle) { return uint64_t(reinterpret_cast<uintptr_t>(handle)); };
  require(!noteCrashesIn(0) && !noteCrashesIn(UINT64_MAX) && !noteCrashesIn(0x0ffffff4) && !noteCrashesIn(number(event.value)) && !noteCrashesIn(number(readOnly.value)) && GetHandleInformation(event.value, &flags) && GetHandleInformation(readOnly.value, &flags) && !crashNote.page, "What is no page was taken for one, or closed");
  require(SetUnhandledExceptionFilter(before) == filterBefore, "Without a page the filter was changed");
}
// This PC's own log: what the Host reads, beside the same events as Windows shows them.
void real() {
  // (A busy event log may not answer in time. The Host looks again later, and so does this.)
  int unread = 0; const auto read = [&](const ProgramNames& names) { for (const auto end = Clock::now() + longest;; Sleep(100)) { const auto one = readProgramCrashes(names); if (one) return *one; const auto error = GetLastError(); ++unread; require(Clock::now() < end, "This PC's log cannot be read: " + std::to_string(error)); } };
  const auto began = Clock::now(); const auto found = read(programs); const auto ms = std::chrono::duration<double, std::milli>(Clock::now() - began).count();
  const auto shown = [](const ProgramNames& names) {
    std::vector<std::pair<uint64_t, std::vector<std::wstring>>> events; const EvtOwned all{EvtQuery(nullptr, L"Application", L"*[System[Provider[@Name='Application Error'] and (EventID=1000)]]", EvtQueryChannelPath | EvtQueryReverseDirection)}; const EvtOwned system{EvtCreateRenderContext(0, nullptr, EvtRenderContextSystem)};
    for (;;) {
      EvtOwned event; DWORD returned = 0, used = 0, count = 0; if (!EvtNext(all.value, 1, &event.value, 5000, 0, &returned)) break;
      EvtRender(nullptr, event.value, EvtRenderEventXml, 0, nullptr, &used, &count); std::wstring xml(used / sizeof(wchar_t) + 1, L'\0'); EvtRender(nullptr, event.value, EvtRenderEventXml, DWORD(xml.size() * sizeof(wchar_t)), xml.data(), &used, &count);
      const auto fields = fieldsOf(xml); const auto values = renderEventValues(system.value, event.value); const uint64_t at = values ? (*values)[EvtSystemTimeCreated].FileTimeVal : 0;
      if (fields.size() && at + toldDays * day > serviceRunUtcNow() && (names.empty() || std::any_of(names.begin(), names.end(), [&](const auto& name) { return name == fields[0]; }))) events.emplace_back(at, fields);
    }
    return events;
  };
  // Every program that crashed here lately, so that there is something to compare.
  ProgramNames every; for (const auto& [at, fields] : shown({})) if (every.size() < 20 && fields[0].find(L'\'') == std::wstring::npos && std::find(every.begin(), every.end(), fields[0]) == every.end()) every.push_back(fields[0]);
  size_t compared = 0, quiet = 0, others = 0;
  if (!every.empty()) {
    // Two reads by the Host that agree, and Windows' own between them: nothing crashed meanwhile.
    std::vector<ProgramCrash> mine, expected; const auto ids = [](const auto& crashes) { std::vector<uint64_t> all; for (const auto& one : crashes) all.push_back(one.id); return all; };
    for (const auto end = Clock::now() + longest;;) {
      mine = read(every); expected.clear(); for (const auto& [at, fields] : shown(every)) if (const auto crash = programCrashOf(at, fields, every)) expected.push_back(*crash);
      if (ids(read(every)) == ids(mine)) break;
      require(Clock::now() < end, "Something crashed here every time the log was read");
    }
    if (expected.size() > toldMost) expected.resize(toldMost);
    limitCrashPlaces(expected); require(mine.size() == expected.size(), "The Host reads " + std::to_string(mine.size()) + " crashes where Windows shows " + std::to_string(expected.size()));
    for (size_t n = 0; n < expected.size(); ++n) { require(mine[n].id == expected[n].id && mine[n].quiet == expected[n].quiet && rowOf(mine[n], written) == rowOf(expected[n], written), "The Host reads another crash than Windows shows"); quiet += mine[n].quiet; } compared = expected.size();
    // A service that stops, and a log full of events that are like the Host's and are none: here those of these programs, by a text
    // that is not the program's name.
    size_t asked = 0; require(!readProgramCrashes(every, [&] { return ++asked == 1; }) && asked == 1 && !programCrashAccess().files([] { return true; }), "A service that stops read on");
    wchar_t self[MAX_PATH]{}; GetModuleFileNameW(nullptr, self, MAX_PATH); const ProgramNames path{self}; const auto looked = [&](size_t most) { for (const auto end = Clock::now() + longest;; Sleep(100)) { asked = 0; const auto none = readProgramCrashes(path, [&] { ++asked; return false; }, most); if (none) { require(none->empty(), "A path was taken for a program"); return asked; } require(Clock::now() < end, "This PC's log cannot be read"); } };
    others = looked(crashEventsMost) - 1; if (others) require(looked(1) == 1, "Events that are no crash of the Host are read without an end");
  }
  std::cout << "{\"case\":\"real\",\"ms\":" << int(ms) << ",\"unread\":" << unread << ",\"compared\":" << compared << ",\"quiet\":" << quiet << ",\"others\":" << others << ",\"host\":["; for (size_t n = 0; n < found.size(); ++n) std::cout << (n ? "," : "") << rowOf(found[n], serviceRunUtcNow()); std::cout << "]}\n";
}
// What no test here can run: the service gives its workers the page, and a worker takes it before it does anything else.
void wired() {
  const auto text = [](const std::filesystem::path& path) { std::ifstream file(path, std::ios::binary); return std::string((std::istreambuf_iterator<char>(file)), {}); };
  const std::filesystem::path source = MULTITAP_SERVICE_SOURCE; const auto service = text(source); const auto at = [&](const char* what, size_t from = 0) { const auto found = service.find(what, from); require(found != std::string::npos, std::string("service.hpp has no ") + what); return found; };
  const auto user = at("class UserWorker {"), page = at("WorkerCrashPage crashPage;", user), told = at("recordWorkerCrash(crashPage,value);", page), made = at("serviceBinding.crash=crashPage.give(process.value);", told), resumed = at("ResumeThread(thread.value)", made), lifetime = at("OwnedWorkerLifetime lifetime_;", resumed);
  const auto worker = at("inline int interactiveWorker("), bound = at("acceptWorkerServiceBinding(bindingPacket", worker), noted = at("noteCrashesIn(parseNativeStreamU64(bindingPacket.get(\"crash\")))", bound), agent = at("Agent worker(", noted);
  require(user < page && lifetime < worker && noted < agent && at("std::make_unique<ProgramCrashReporter>()") > worker, "The page or the reporter is in another place");
  // Both ways a service ends join the reporter before they say that it stopped.
  size_t ends = 0, from = worker; for (size_t next; (next = service.find("liveReports.reset();", from)) != std::string::npos; from = next + 1, ++ends) { const auto ours = at("programCrashes.reset();", next), rows = at("hostLogWriter().written(hostLogStopMs)", next), stopped = at("reportService(SERVICE_STOPPED", next); require(ours < rows && rows < stopped, "A service says that it stopped while the log is still read"); }
  require(ends == 2, "A service ends in " + std::to_string(ends) + " places");
  // Nobody else writes a hostAction 314.
  const std::regex constant(R"([Aa]ction\w*\s*=\s*314\b)"), record(R"("action"\s*,\s*(u?int\d+_t\()?314\b)"); unsigned constants = 0, files = 0;
  for (const auto& entry : std::filesystem::directory_iterator(source.parent_path())) {
    const auto name = entry.path().filename().string(); if ((entry.path().extension() != ".hpp" && entry.path().extension() != ".cpp") || name.find("_test") != std::string::npos) continue; const auto one = text(entry.path()); ++files;
    constants += unsigned(std::distance(std::sregex_iterator(one.begin(), one.end(), constant), std::sregex_iterator())); require(!std::regex_search(one, record), "a bare hostAction 314 in " + name);
  }
  require(files > 100 && constants == 1, "hostAction 314 has " + std::to_string(constants) + " names in " + std::to_string(files) + " files");
}
}
int wmain(int argc, wchar_t** argv) try {
  if (argc == 3 && std::wstring(argv[1]) == L"--crash") return child(argv[2]);
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  modules(); fields(); record(); limits(); once(); journey(); reporter(); walk(); page(); wired(); crashes(); reported(); real();
  std::cout << "{\"kind\":\"crash-place\",\"passed\":13,\"checks\":" << checks << ",\"slowestNoteUs\":" << slowest << "}\n"; return 0;
} catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
