// How earlier runs of the app ended (windows/runner/earlier_ends.h): the
// fields of Windows' own crash and hang events, the run's mark in a volatile
// key of the test's own, and (with --live) a real crash of a copy of this test
// read back from the Application log.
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

void Mark() {
  const std::wstring key = L"Software\\MultitapEarlierEndsTest" + std::to_wstring(GetCurrentProcessId()), running = key + ends::kRunningKey;
  {
    ends::RunMark first(key);
    Check(!first.Begin(), "the first run finds no mark");
    first.End();
  }
  {
    ends::RunMark second(key);
    Check(!second.Begin(), "a run that ended by itself leaves none");
  }  // gone without End, as a crash
  const int64_t now = ends::NowMs();
  ends::RunMark third(key);
  const auto lost = third.Begin();
  Check(lost.has_value(), "a run that did not is found by the next");
  Check(lost && *lost <= now && *lost > now - 60000, "with the time it began");
  third.End();
  ends::RunMark fourth(key);
  Check(!fourth.Begin(), "and is found once");
  fourth.End();
  HKEY left = nullptr;
  Check(RegOpenKeyExW(HKEY_CURRENT_USER, running.c_str(), 0, KEY_READ, &left) == ERROR_FILE_NOT_FOUND, "an ordinary end removes the mark");
  if (left) RegCloseKey(left);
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
