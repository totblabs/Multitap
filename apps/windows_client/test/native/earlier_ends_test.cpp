// How earlier runs of the app ended (windows/runner/earlier_ends.h): the
// fields of Windows' own crash and hang events, the run's mark in a volatile
// key of the test's own, and (with --live) a real crash of a copy of this test
// read back from the Application log. Other runs of the app are real processes
// (this program again, with --mark): one that ends, one that goes away, one
// that still lives beside this one, as the same user's app in another session.
//   multitap_earlier_ends_test [--live | --read <program.exe>]
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "earlier_ends.h"
#include "../../../../native/windows_admin/update_relaunch.hpp"

namespace ends = multitap::earlier_ends;

namespace {
int failures = 0, checks = 0;
void Check(bool ok, const char* what) {
  ++checks;
  if (!ok) {
    ++failures;
    std::printf("FAIL %s\n", what);
  }
}

const std::vector<std::wstring> kCrash{L"Multitap.exe", L"1.1.66.321", L"6b26090a", L"atidxx64.dll", L"31.0.21921.1000", L"0x65c2f0aa", L"c0000005", L"000000000004d79a", L"0x1a2c"};

void Fields() {
  const auto crash = ends::FromEvent(1000, 1797493697000, kCrash);
  Check(crash && crash->kind == ends::kCrash, "a crash is a crash");
  Check(crash && crash->version == 1001066, "its version is one number");
  Check(crash && crash->code == 0xc0000005u, "its exception code is read without 0x");
  Check(crash && crash->offset == 0x4d79au, "its offset");
  Check(crash && crash->module == ends::kAmd, "its module is the AMD driver");
  Check(crash && crash->module_stamp == 0x65c2f0aau, "the module's stamp is read with 0x");
  Check(crash && crash->module_hash == ends::NameHash(L"ATIDXX64.DLL"), "the name's hash ignores case");
  Check(crash && crash->at_ms == 1797493697000, "its time");
  Check(!ends::FromEvent(1000, 1, {L"MultitapHost.exe", L"1.1.83.0", L"0", L"ntdll.dll", L"1", L"0", L"c0000005", L"1"}), "another program's crash is not ours");
  Check(!ends::FromEvent(1000, 1, {L"Multitap.exe", L"1.1.66.321"}), "a crash without its fields is refused");
  Check(!ends::FromEvent(1001, 1, kCrash), "another event is refused");
  Check(!ends::FromEvent(1000, 0, kCrash), "an event without a time is refused");
  const auto hang = ends::FromEvent(1002, 5, {L"multitap.exe", L"1.1.68.323", L"1a2c"});
  Check(hang && hang->kind == ends::kHang && hang->version == 1001068 && hang->code == 0 && hang->module == 0, "a hang carries its version only");
}

void Numbers() {
  Check(ends::VersionNumber(L"1.2.3") == 1002003 && ends::VersionNumber(L"1.1.71.326") == 1001071, "versions");
  for (const auto* bad : {L"", L"1.2", L"1.2.", L"a.b.c", L"1.2.1000", L"1.2.3x", L"0x1", L"10000.1.1"}) Check(ends::VersionNumber(bad) == 0, "a bad version is 0");
  Check(ends::Hex(L"0xc0000409") == 0xc0000409u && ends::Hex(L"FFFFFFFF") == 0xffffffffu && ends::Hex(L"0x1ffffffff") == 0xffffffffu, "hexadecimal, no more than 32 bits");
  Check(ends::Hex(L"") == 0 && ends::Hex(L"0x") == 0 && ends::Hex(L"12g") == 0, "other text is 0");
  Check(ends::NameHash(L"") == 2166136261u && ends::NameHash(L"a.dll") != ends::NameHash(L"b.dll"), "hashes differ");
  const std::pair<const wchar_t*, uint32_t> kinds[]{{L"Multitap.exe", ends::kApp}, {L"flutter_windows.dll", ends::kFlutter}, {L"app.so", ends::kDart}, {L"ntdll.dll", ends::kNtdll},
      {L"KERNELBASE.dll", ends::kKernel}, {L"VCRUNTIME140_1.dll", ends::kRuntime}, {L"d3d11.dll", ends::kDirect3D}, {L"amdxx64.dll", ends::kAmd}, {L"igd10iumd64.dll", ends::kIntel},
      {L"igd11dxva64.dll", ends::kIntel}, {L"nvwgf2umx.dll", ends::kNvidia}, {L"msmpeg2vdec.dll", ends::kMedia}, {L"combase.dll", ends::kCom}, {L"windows.storage.dll", ends::kShell},
      {L"EmbeddedBrowserWebView.dll", ends::kWebView}, {L"AudioSes.dll", ends::kAudio}, {L"something.dll", ends::kOther}, {L"", ends::kOther}};
  for (const auto& [name, kind] : kinds) Check(ends::ModuleKindOf(name) == kind, "the module's kind");
}

// Another run of the app: this program with --mark <key> <end|leave|hold|wait>.
//   end: its mark, then its ordinary end.   leave: its mark, then gone without the end (code 3).
//   hold: its mark, the "ready" event, then it stays until it is ended.   wait: no mark, it only stays.
struct Other {
  HANDLE process = nullptr;
  DWORD number = 0;
  ~Other() {
    if (!process) return;
    TerminateProcess(process, 9);
    WaitForSingleObject(process, 10000);
    CloseHandle(process);
  }
  DWORD Wait() const {
    DWORD code = 99;
    if (WaitForSingleObject(process, 20000) == WAIT_OBJECT_0) GetExitCodeProcess(process, &code);
    return code;
  }
  void EndFromOutside() const {
    TerminateProcess(process, 9);
    WaitForSingleObject(process, 10000);
  }
};
std::wstring ReadyName(DWORD parent) { return L"Local\\MultitapEarlierEndsReady" + std::to_wstring(parent); }
void Start(Other& other, const std::wstring& key, const wchar_t* mode) {
  wchar_t self[MAX_PATH]{};
  GetModuleFileNameW(nullptr, self, MAX_PATH);
  const HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, ReadyName(GetCurrentProcessId()).c_str());
  std::wstring command = L"\"" + std::wstring(self) + L"\" --mark \"" + key + L"\" " + mode + L" " + std::to_wstring(GetCurrentProcessId());
  STARTUPINFOW startup{sizeof(startup)};
  PROCESS_INFORMATION process{};
  if (CreateProcessW(self, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) {
    CloseHandle(process.hThread);
    other.process = process.hProcess;
    other.number = process.dwProcessId;
    if (!wcscmp(mode, L"hold") || !wcscmp(mode, L"wait")) Check(WaitForSingleObject(ready, 20000) == WAIT_OBJECT_0, "the other run is there");
  } else {
    Check(false, "the other run starts");
  }
  if (ready) CloseHandle(ready);
}
int OtherRun(const std::wstring& key, const wchar_t* mode, DWORD parent) {
  ends::RunMark mark(key);
  if (wcscmp(mode, L"wait")) mark.Begin();
  if (!wcscmp(mode, L"end")) { mark.End(); return 0; }
  if (!wcscmp(mode, L"leave")) return 3;
  if (const HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, ReadyName(parent).c_str())) {
    SetEvent(ready);
    CloseHandle(ready);
  }
  Sleep(60000);  // ended from outside long before; by itself if the test went away
  mark.End();
  return 0;
}

bool Exists(const std::wstring& key) {
  HKEY found = nullptr;
  const bool there = RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_READ, &found) == ERROR_SUCCESS;
  if (found) RegCloseKey(found);
  return there;
}
// A mark as a run of process `number` wrote it; created 0: the key without its values.
void WriteMark(const std::wstring& running, const std::wstring& name, uint64_t created, uint64_t started) {
  HKEY key = nullptr;
  if (RegCreateKeyExW(HKEY_CURRENT_USER, (running + L"\\" + name).c_str(), 0, nullptr, REG_OPTION_VOLATILE, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
    Check(false, "a mark can be written");
    return;
  }
  if (created) {
    RegSetValueExW(key, L"Started", 0, REG_QWORD, reinterpret_cast<const BYTE*>(&started), sizeof(started));
    RegSetValueExW(key, L"Created", 0, REG_QWORD, reinterpret_cast<const BYTE*>(&created), sizeof(created));
  }
  RegCloseKey(key);
}
uint64_t CreatedOf(HANDLE process) { return ends::ProcessCreated(process); }

void Mark() {
  const std::wstring key = L"Software\\MultitapEarlierEndsTest" + std::to_wstring(GetCurrentProcessId()), running = key + ends::kRunningKey;
  {
    ends::RunMark first(key);
    Check(!first.Begin(), "the first run finds no mark");
    Check(Exists(running + L"\\" + std::to_wstring(GetCurrentProcessId())), "its own mark is there while it runs");
    first.End();
    Check(!Exists(running), "an ordinary end removes the mark");
  }
  {
    Other ended;
    Start(ended, key, L"end");
    Check(ended.Wait() == 0, "a run that ends by itself");
    ends::RunMark next(key);
    Check(!next.Begin(), "leaves none");
    next.End();
  }
  {
    const int64_t before = ends::NowMs();
    Other gone;
    Start(gone, key, L"leave");
    Check(gone.Wait() == 3, "a run that goes away without its end");
    // Its process is over, though this test still holds it: an app that crashed can stay like that for seconds.
    ends::RunMark third(key);
    const auto lost = third.Begin();
    Check(lost.has_value(), "is found by the next");
    Check(lost && *lost >= before - 1000 && *lost <= ends::NowMs(), "with the time it began");
    third.End();
    ends::RunMark fourth(key);
    Check(!fourth.Begin(), "and is found once");
    fourth.End();
    Check(!Exists(running), "and nothing is left of it");
  }
  // One user, two Windows sessions: the other session's app is a run that still lives.
  {
    const int64_t before = ends::NowMs();
    Other other;
    Start(other, key, L"hold");
    const std::wstring theirs = running + L"\\" + std::to_wstring(other.number);
    Check(Exists(theirs), "the other run's mark is there");
    {
      ends::RunMark beside(key);
      Check(!beside.Begin(), "a run that still lives is not told as lost");
      Check(Exists(theirs), "and its mark stays");
      beside.End();
      Check(Exists(theirs), "the end of one run leaves the other's mark");
    }
    other.EndFromOutside();
    ends::RunMark after(key);
    const auto lost = after.Begin();
    Check(lost && *lost >= before - 1000 && *lost <= ends::NowMs(), "ended from outside, it is told by the next run with its time");
    Check(!Exists(theirs), "and its mark is removed");
    after.End();
    ends::RunMark once(key);
    Check(!once.Begin(), "told once");
    once.End();
    Check(!Exists(running), "nothing is left");
  }
  // Windows gives a process number again: the number alone does not make a run live.
  {
    Other stranger;
    Start(stranger, key, L"wait");
    const std::wstring name = std::to_wstring(stranger.number);
    const uint64_t created = CreatedOf(stranger.process);
    Check(created != 0, "a process has the moment it began");
    WriteMark(running, name, created + 1, 5000);
    {
      ends::RunMark next(key);
      const auto lost = next.Begin();
      Check(lost && *lost == 5000, "a mark whose number now belongs to another process is a lost run");
      Check(!Exists(running + L"\\" + name), "and is removed");
      next.End();
    }
    WriteMark(running, name, created, 6000);
    {
      ends::RunMark next(key);
      Check(!next.Begin(), "the same number and the same beginning: that run lives");
      next.End();
      Check(Exists(running + L"\\" + name), "and keeps its mark");
    }
    RegDeleteTreeW(HKEY_CURRENT_USER, running.c_str());
  }
  // Two runs went away before the next one started: the newest is told, both marks go.
  {
    Other one, two;
    Start(one, key, L"end");
    Start(two, key, L"end");
    Check(one.Wait() == 0 && two.Wait() == 0, "two runs that are over");
    WriteMark(running, std::to_wstring(one.number), 1, 7000);
    WriteMark(running, std::to_wstring(two.number), 1, 9000);
    ends::RunMark next(key);
    const auto lost = next.Begin();
    Check(lost && *lost == 9000, "of two lost runs the newest is told");
    next.End();
    Check(!Exists(running), "and both marks are removed");
  }
  // What is no mark is left alone: a name that is no number, a key a run is still writing.
  {
    WriteMark(running, L"notes", 1, 1);
    WriteMark(running, L"4", 0, 0);
    ends::RunMark next(key);
    Check(!next.Begin(), "what is no mark is not told");
    next.End();
    Check(Exists(running + L"\\notes") && Exists(running + L"\\4"), "and not removed");
    RegDeleteTreeW(HKEY_CURRENT_USER, running.c_str());
  }
  // An app before 1.1.88 left its mark (in the key itself) while another run lives.
  {
    Other other;
    Start(other, key, L"hold");
    HKEY old = nullptr;
    Check(RegOpenKeyExW(HKEY_CURRENT_USER, running.c_str(), 0, KEY_SET_VALUE, &old) == ERROR_SUCCESS, "the key of the marks");
    const DWORD process = 4;
    const uint64_t started = 4000;
    RegSetValueExW(old, L"Process", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&process), sizeof(process));
    RegSetValueExW(old, L"Started", 0, REG_QWORD, reinterpret_cast<const BYTE*>(&started), sizeof(started));
    RegCloseKey(old);
    ends::RunMark next(key);
    const auto lost = next.Begin();
    Check(lost && *lost == 4000, "an older app's mark is told");
    next.End();
    Check(Exists(running + L"\\" + std::to_wstring(other.number)), "the living run keeps its mark");
    ends::RunMark again(key);
    Check(!again.Begin(), "and the older mark is told once");
    again.End();
  }
  RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str());

  const std::wstring product = key + L"Product";
  Check(ends::ReportedMs(product.c_str()) == 0, "nothing was reported yet");
  ends::SetReportedMs(1797493697123, product.c_str());
  Check(ends::ReportedMs(product.c_str()) == 1797493697123, "the newest reported event is kept");
  RegDeleteKeyW(HKEY_CURRENT_USER, product.c_str());
}

// An update started inside the app writes its record below the product's key.
bool UpdateCanBeRecorded(const std::wstring& product) {
  multitap::relaunch::Record record;
  record.fromVersion = "1.1.72";
  record.toVersion = "1.1.73";
  record.token = multitap::relaunch::NewToken();
  record.created = multitap::relaunch::NowFileTime();
  const multitap::relaunch::Store store(product + ends::kLastingKey);
  return store.Write(multitap::relaunch::Product::Client, record) && store.Read(multitap::relaunch::Product::Client).has_value();
}

// The mark is made on a PC that never updated from inside the app, where the
// product's key does not exist yet, and on one app 1.1.72 ran on.
void ProductKey() {
  const std::wstring product = L"Software\\MultitapEarlierEndsKeyTest" + std::to_wstring(GetCurrentProcessId()), running = product + ends::kRunningKey;
  {
    ends::RunMark mark(product);
    Check(!mark.Begin(), "a new PC: the first run finds no mark");
    Check(UpdateCanBeRecorded(product), "and an update can be recorded while the app runs");
    ends::SetReportedMs(1797493697123, product.c_str());
    mark.End();
    ends::RunMark next(product);
    Check(!next.Begin() && UpdateCanBeRecorded(product), "and on the next run");
    Check(ends::ReportedMs(product.c_str()) == 1797493697123, "the reported event stays");
    next.End();
  }
  RegDeleteTreeW(HKEY_CURRENT_USER, product.c_str());

  // As 1.1.72 left it: its call made the product's key too.
  HKEY key = nullptr;
  Check(RegCreateKeyExW(HKEY_CURRENT_USER, running.c_str(), 0, nullptr, REG_OPTION_VOLATILE, KEY_SET_VALUE, nullptr, &key, nullptr) == ERROR_SUCCESS, "1.1.72's mark");
  const DWORD process = 4;
  const uint64_t started = uint64_t(ends::NowMs()) - 5000;
  RegSetValueExW(key, L"Process", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&process), sizeof(process));
  RegSetValueExW(key, L"Started", 0, REG_QWORD, reinterpret_cast<const BYTE*>(&started), sizeof(started));
  RegCloseKey(key);
  ends::SetReportedMs(1797493697123, product.c_str());
  Check(!UpdateCanBeRecorded(product), "1.1.72's key refuses an update's record");
  ends::RunMark healed(product);
  const auto lost = healed.Begin();
  Check(lost && *lost == int64_t(started), "a run of 1.1.72 that went away is still told");
  Check(UpdateCanBeRecorded(product), "an update can be recorded again");
  Check(ends::ReportedMs(product.c_str()) == 1797493697123, "the reported event is carried over");
  healed.End();
  ends::RunMark after(product);
  Check(!after.Begin(), "the mark is told once");
  after.End();
  RegDeleteTreeW(HKEY_CURRENT_USER, product.c_str());
}

void Print(const std::vector<ends::End>& list) {
  for (const auto& end : list)
    std::printf("  kind %u, %lld s ago, version %u, code 0x%08x, module kind %u hash 0x%08x stamp 0x%08x, offset 0x%x\n", end.kind,
                static_cast<long long>((ends::NowMs() - end.at_ms) / 1000), end.version, end.code, end.module, end.module_hash, end.module_stamp, end.offset);
}

// A copy of this program crashes for real; Windows writes the event; it is read back.
void Live() {
  wchar_t self[MAX_PATH]{}, folder[MAX_PATH]{};
  GetModuleFileNameW(nullptr, self, MAX_PATH);
  GetTempPathW(MAX_PATH, folder);
  const std::wstring name = L"MultitapEndsSample" + std::to_wstring(GetCurrentProcessId()) + L".exe", copy = std::wstring(folder) + name;
  Check(CopyFileW(self, copy.c_str(), FALSE) != FALSE, "the sample program is copied");
  const int64_t before = ends::NowMs();
  std::wstring command = L"\"" + copy + L"\" --crash";
  STARTUPINFOW startup{sizeof(startup)};
  PROCESS_INFORMATION process{};
  if (CreateProcessW(copy.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_DEFAULT_ERROR_MODE, nullptr, nullptr, &startup, &process)) {
    WaitForSingleObject(process.hProcess, 60000);
    DWORD code = 0;
    GetExitCodeProcess(process.hProcess, &code);
    Check(code == 0xc0000005u, "the sample crashed");
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
  }
  std::vector<ends::End> found;
  for (int i = 0; i < 60 && found.empty(); ++i) {
    Sleep(500);
    found = ends::Read(name, before);
  }
  Print(found);
  Check(found.size() == 1, "Windows' record of the crash is found");
  if (!found.empty()) {
    Check(found[0].kind == ends::kCrash && found[0].code == 0xc0000005u, "with its exception code");
    Check(found[0].module_hash == ends::NameHash(name), "and the module it happened in");
    Check(found[0].at_ms >= before && found[0].at_ms <= ends::NowMs(), "at its time");
    Check(ends::Read(name, found[0].at_ms).empty(), "once reported it is not read again");
  }
  DeleteFileW(copy.c_str());
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc > 1 && !wcscmp(argv[1], L"--crash")) {
    volatile int* nowhere = nullptr;
    *nowhere = 1;
    return 1;
  }
  if (argc > 4 && !wcscmp(argv[1], L"--mark")) return OtherRun(argv[2], argv[3], DWORD(wcstoul(argv[4], nullptr, 10)));
  if (argc > 2 && !wcscmp(argv[1], L"--read")) {
    const auto start = GetTickCount64();
    const auto list = ends::Read(argv[2], 0);
    std::printf("%zu events, %llu ms\n", list.size(), static_cast<unsigned long long>(GetTickCount64() - start));
    Print(list);
    return 0;
  }
  Fields();
  Numbers();
  Mark();
  ProductKey();
  if (argc > 1 && !wcscmp(argv[1], L"--live")) Live();
  std::printf("earlier_ends: %d checks, %d failed\n", checks, failures);
  return failures ? 1 : 0;
}
