#pragma once
// earlier-ends-v1: how earlier runs of this app ended when they did not end by
// themselves. An app that crashed, or that its user ended because it no longer
// answered, cannot say so; the next run does.
//
// Two sources, both read by the launcher and neither needing any setting:
//  * RunMark, a volatile registry key the run writes at its start and deletes
//    at its ordinary end. Windows drops a volatile key at sign-out, shutdown
//    and restart, so a mark whose run is gone means the app alone went away.
//    Each run has a mark of its own: one user can have the app open in two
//    Windows sessions (a terminal server), and neither is the other's lost run.
//  * Windows' own Application log, which every user may read: the events
//    "Application Error" 1000 (a crash) and "Application Hang" 1002 (ended
//    while not answering) of this app's executable.
//
// Only numbers leave this file: the kind, the age, the exception code, the
// faulting module as a short fixed list and a hash of its file name, its build
// stamp and the offset in it. Never a path, a user or a computer name.
#include <windows.h>
#include <winevt.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cwchar>
#include <cwctype>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace multitap::earlier_ends {

constexpr wchar_t kProductKey[] = L"Software\\Multitap";
constexpr wchar_t kRunningKey[] = L"\\Running";         // below it: volatile, the run's mark
constexpr wchar_t kLastingKey[] = L"\\UpdateHandoff";  // below it: lasting, update_relaunch.hpp's
constexpr wchar_t kReportedValue[] = L"EarlierEndsReported";
constexpr wchar_t kExecutable[] = L"Multitap.exe";
// How far back and how many: an app that crashes often says the same thing.
constexpr int64_t kOldestMs = 14LL * 86400000;
constexpr size_t kMost = 8;

enum Kind : uint32_t { kCrash = 1, kHang = 2 };

struct End {
  uint32_t kind = 0;
  int64_t at_ms = 0;         // Unix ms
  uint32_t version = 0;      // 1.2.3 -> 1002003 (product_log.dart logVersion)
  uint32_t code = 0;         // exception code
  uint32_t module = 0;       // ModuleKind
  uint32_t module_hash = 0;  // FNV-1a of the lower-case file name
  uint32_t module_stamp = 0; // the module's build stamp
  uint32_t offset = 0;       // in the module
};

// 1.2.3[.4] as one number; 0 when it is anything else.
inline uint32_t VersionNumber(const std::wstring& text) {
  uint32_t parts[3]{};
  size_t at = 0;
  for (int i = 0; i < 3; ++i) {
    if (i && (at >= text.size() || text[at++] != L'.')) return 0;
    size_t digits = 0;
    while (at < text.size() && text[at] >= L'0' && text[at] <= L'9' && digits < 4) {
      parts[i] = parts[i] * 10 + uint32_t(text[at++] - L'0');
      ++digits;
    }
    if (!digits || parts[i] > 999) return 0;
  }
  if (at < text.size() && text[at] != L'.') return 0;
  return parts[0] * 1000000 + parts[1] * 1000 + parts[2];
}

// Hexadecimal text with or without 0x; a value past 32 bits is the largest one.
inline uint32_t Hex(const std::wstring& text) {
  size_t at = text.size() > 1 && text[0] == L'0' && (text[1] == L'x' || text[1] == L'X') ? 2 : 0;
  if (at >= text.size()) return 0;
  uint64_t value = 0;
  for (; at < text.size(); ++at) {
    const wchar_t c = text[at];
    const int digit = c >= L'0' && c <= L'9' ? c - L'0' : c >= L'a' && c <= L'f' ? c - L'a' + 10 : c >= L'A' && c <= L'F' ? c - L'A' + 10 : -1;
    if (digit < 0) return 0;
    value = value * 16 + uint64_t(digit);
    if (value > 0xffffffffull) return 0xffffffffu;
  }
  return uint32_t(value);
}

inline std::wstring Lower(std::wstring text) {
  for (auto& c : text) c = wchar_t(towlower(c));
  return text;
}

inline uint32_t NameHash(const std::wstring& name) {
  uint32_t hash = 2166136261u;
  for (const wchar_t c : Lower(name)) {
    hash = (hash ^ (uint32_t(c) & 0xff)) * 16777619u;
    hash = (hash ^ (uint32_t(c) >> 8)) * 16777619u;
  }
  return hash;
}

// The faulting module, coarse on purpose: ours, Flutter, the C runtime, the
// graphics driver of which maker, media, shell and COM, the web view.
enum ModuleKind : uint32_t {
  kOther = 0, kApp = 1, kFlutter = 2, kDart = 3, kNtdll = 4, kKernel = 5, kRuntime = 6, kDirect3D = 7,
  kAmd = 8, kIntel = 9, kNvidia = 10, kMedia = 11, kCom = 12, kShell = 13, kWebView = 14, kAudio = 15,
};
inline uint32_t ModuleKindOf(const std::wstring& file) {
  const std::wstring name = Lower(file);
  const auto starts = [&name](const wchar_t* prefix) { return name.compare(0, wcslen(prefix), prefix) == 0; };
  if (name == L"multitap.exe") return kApp;
  if (name == L"flutter_windows.dll") return kFlutter;
  if (name == L"app.so") return kDart;
  if (name == L"ntdll.dll") return kNtdll;
  if (name == L"kernelbase.dll" || name == L"kernel32.dll") return kKernel;
  if (name == L"ucrtbase.dll" || starts(L"vcruntime") || starts(L"msvcp")) return kRuntime;
  if (starts(L"d3d") || name == L"dxgi.dll" || name == L"dcomp.dll" || name == L"dxcore.dll") return kDirect3D;
  if (starts(L"ati") || starts(L"amd")) return kAmd;
  if (starts(L"ig") || starts(L"intel") || starts(L"media_bin") || starts(L"mfx_")) return kIntel;
  if (starts(L"nv")) return kNvidia;
  if (starts(L"mf") || starts(L"msmpeg2") || name == L"msvproc.dll" || name == L"rtworkq.dll") return kMedia;
  if (name == L"ole32.dll" || name == L"combase.dll" || name == L"oleaut32.dll" || name == L"rpcrt4.dll") return kCom;
  if (name == L"shell32.dll" || name == L"explorerframe.dll" || starts(L"windows.storage") || name == L"shcore.dll" || name == L"shlwapi.dll") return kShell;
  if (starts(L"embeddedbrowserwebview") || starts(L"webview2")) return kWebView;
  if (name == L"audioses.dll" || name == L"mmdevapi.dll" || starts(L"opus")) return kAudio;
  return kOther;
}

// One event as its fields in order.
// 1000: program, version, stamp, module, module version, module stamp, code, offset, ...
// 1002: program, version, ...
inline std::optional<End> FromEvent(uint32_t id, int64_t at_ms, const std::vector<std::wstring>& fields, const std::wstring& executable = kExecutable) {
  if (fields.size() < 2 || Lower(fields[0]) != Lower(executable) || at_ms <= 0) return std::nullopt;
  End end;
  end.at_ms = at_ms;
  end.version = VersionNumber(fields[1]);
  if (id == 1002) { end.kind = kHang; return end; }
  if (id != 1000 || fields.size() < 8) return std::nullopt;
  end.kind = kCrash;
  end.module = ModuleKindOf(fields[3]);
  end.module_hash = NameHash(fields[3]);
  end.module_stamp = Hex(fields[5]);
  end.code = Hex(fields[6]);
  end.offset = Hex(fields[7]);
  return end;
}

inline int64_t UnixMs(uint64_t file_time) { return int64_t(file_time / 10000) - 11644473600000LL; }
inline int64_t NowMs() {
  FILETIME now{};
  GetSystemTimeAsFileTime(&now);
  return UnixMs((uint64_t(now.dwHighDateTime) << 32) | now.dwLowDateTime);
}

// The events of `executable` after `after_ms`, newest first. Reading the log
// takes a moment on a full one: never on the window's thread. The library is
// loaded here, so a start without this read costs nothing.
inline std::vector<End> Read(const std::wstring& executable, int64_t after_ms, size_t most = kMost) {
  std::vector<End> ends;
  const HMODULE library = LoadLibraryExW(L"wevtapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!library) return ends;
#pragma warning(push)
#pragma warning(disable : 4191)
  const auto query = reinterpret_cast<decltype(&EvtQuery)>(GetProcAddress(library, "EvtQuery"));
  const auto next = reinterpret_cast<decltype(&EvtNext)>(GetProcAddress(library, "EvtNext"));
  const auto render = reinterpret_cast<decltype(&EvtRender)>(GetProcAddress(library, "EvtRender"));
  const auto context = reinterpret_cast<decltype(&EvtCreateRenderContext)>(GetProcAddress(library, "EvtCreateRenderContext"));
  const auto close = reinterpret_cast<decltype(&EvtClose)>(GetProcAddress(library, "EvtClose"));
#pragma warning(pop)
  if (!query || !next || !render || !context || !close) { FreeLibrary(library); return ends; }
  const std::wstring filter = L"*[System[Provider[@Name='Application Error' or @Name='Application Hang'] and (EventID=1000 or EventID=1002) and TimeCreated[timediff(@SystemTime) <= " +
      std::to_wstring(kOldestMs) + L"]] and EventData[Data='" + executable + L"']]";
  const EVT_HANDLE found = query(nullptr, L"Application", filter.c_str(), EvtQueryChannelPath | EvtQueryReverseDirection);
  const EVT_HANDLE system = context(0, nullptr, EvtRenderContextSystem), user = context(0, nullptr, EvtRenderContextUser);
  const auto values = [&render](EVT_HANDLE with, EVT_HANDLE event, std::vector<uint8_t>& buffer) -> DWORD {
    DWORD used = 0, count = 0;
    render(with, event, EvtRenderEventValues, 0, nullptr, &used, &count);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || used > 1 << 20) return 0;
    buffer.assign(used, 0);
    return render(with, event, EvtRenderEventValues, used, buffer.data(), &used, &count) ? count : 0;
  };
  if (found && system && user) {
    EVT_HANDLE event = nullptr;
    DWORD returned = 0;
    while (ends.size() < most && next(found, 1, &event, 2000, 0, &returned) && returned == 1) {
      std::vector<uint8_t> head, data;
      const DWORD head_count = values(system, event, head), data_count = values(user, event, data);
      const auto* fields = reinterpret_cast<const EVT_VARIANT*>(head.data());
      if (head_count > EvtSystemTimeCreated && data_count && fields[EvtSystemEventID].Type == EvtVarTypeUInt16 &&
          fields[EvtSystemTimeCreated].Type == EvtVarTypeFileTime) {
        std::vector<std::wstring> texts;
        const auto* items = reinterpret_cast<const EVT_VARIANT*>(data.data());
        for (DWORD i = 0; i < data_count && i < 8; ++i) {
          const EVT_VARIANT& item = items[i];
          wchar_t number[24]{};
          switch (item.Type) {
            case EvtVarTypeString: texts.emplace_back(item.StringVal ? item.StringVal : L""); break;
            case EvtVarTypeUInt32: case EvtVarTypeHexInt32: swprintf(number, 24, L"0x%x", item.UInt32Val); texts.emplace_back(number); break;
            case EvtVarTypeUInt64: case EvtVarTypeHexInt64: swprintf(number, 24, L"0x%llx", item.UInt64Val); texts.emplace_back(number); break;
            default: texts.emplace_back();
          }
        }
        const int64_t at = UnixMs(fields[EvtSystemTimeCreated].FileTimeVal);
        if (at <= after_ms) { close(event); break; }  // newest first: the rest was reported before
        if (auto end = FromEvent(fields[EvtSystemEventID].UInt16Val, at, texts, executable)) ends.push_back(*end);
      }
      close(event);
      event = nullptr;
    }
  }
  if (user) close(user);
  if (system) close(system);
  if (found) close(found);
  FreeLibrary(library);
  return ends;
}

// The newest event already reported, so a crash is said once.
inline int64_t ReportedMs(const wchar_t* key = kProductKey) {
  uint64_t value = 0;
  DWORD size = sizeof(value);
  return RegGetValueW(HKEY_CURRENT_USER, key, kReportedValue, RRF_RT_REG_QWORD, nullptr, &value, &size) == ERROR_SUCCESS ? int64_t(value) : 0;
}
inline void SetReportedMs(int64_t at_ms, const wchar_t* key = kProductKey) {
  const uint64_t value = at_ms > 0 ? uint64_t(at_ms) : 0;
  RegSetKeyValueW(HKEY_CURRENT_USER, key, kReportedValue, REG_QWORD, &value, sizeof(value));
}

// The product's key must outlive the sign-in. Windows gives every key that one
// call makes on its way that call's option, and refuses a lasting key below a
// volatile one: a mark that was the first to need the product's key left no
// place for an update's record (update_relaunch.hpp), and the app could not be
// updated from inside. App 1.1.72 did that where no update had run before. A
// volatile key holds only what is gone at the next sign-in anyway, so it is
// made anew; the reported time, meant to last, is carried over.
inline bool KeepProductKey(const std::wstring& product) {
  const std::wstring lasting = product + kLastingKey;
  const auto create = [&lasting] {
    HKEY key = nullptr;
    const LSTATUS status = RegCreateKeyExW(HKEY_CURRENT_USER, lasting.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_QUERY_VALUE, nullptr, &key, nullptr);
    if (status == ERROR_SUCCESS) RegCloseKey(key);
    return status;
  };
  LSTATUS status = create();
  if (status == ERROR_CHILD_MUST_BE_VOLATILE) {
    const int64_t reported = ReportedMs(product.c_str());
    if (RegDeleteTreeW(HKEY_CURRENT_USER, product.c_str()) != ERROR_SUCCESS) return false;
    status = create();
    if (status == ERROR_SUCCESS && reported) SetReportedMs(reported, product.c_str());
  }
  return status == ERROR_SUCCESS;
}

// When a process began, as Windows counts it. With its number that names one
// run for good: Windows gives a number again once its process is gone.
inline uint64_t ProcessCreated(HANDLE process) {
  FILETIME created{}, exited{}, kernel{}, user{};
  return GetProcessTimes(process, &created, &exited, &kernel, &user) ? (uint64_t(created.dwHighDateTime) << 32) | created.dwLowDateTime : 0;
}
// Whether the run that wrote a mark is still there: a process of that number
// that began at that moment and has not ended. A process that may not be
// opened is another account's: this user's app, in any of their sessions, may.
inline bool RunLives(DWORD process, uint64_t created) {
  if (!process || !created) return false;
  const HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, process);
  if (!handle) return false;
  const bool lives = ProcessCreated(handle) == created && WaitForSingleObject(handle, 0) == WAIT_TIMEOUT;
  CloseHandle(handle);
  return lives;
}

// The run's own mark (see the top of the file): a key named by its process
// below the user's "Running" key, with the time the run began and the moment
// Windows made its process. Begin: when the newest run that left its mark
// behind began (Unix ms, 0 unknown), no value if none did. A mark whose run
// still lives is another session's app and stays. End: this run's ordinary end.
class RunMark {
 public:
  explicit RunMark(std::wstring product = kProductKey)
      : product_(std::move(product)), key_(product_ + kRunningKey), own_(key_ + L"\\" + std::to_wstring(GetCurrentProcessId())) {}
  std::optional<int64_t> Begin() {
    std::optional<int64_t> lost;
    const auto tell = [&lost](uint64_t started) {
      if (!lost || int64_t(started) > *lost) lost = int64_t(started);
    };
    // Apps 1.1.72 to 1.1.87 kept one mark for the user in the key itself. Their
    // run is over (an update closes the app first): what is left was lost.
    DWORD process = 0, size = sizeof(process);
    if (RegGetValueW(HKEY_CURRENT_USER, key_.c_str(), L"Process", RRF_RT_REG_DWORD, nullptr, &process, &size) == ERROR_SUCCESS) {
      tell(Number(key_, L"Started"));
      RegDeleteKeyValueW(HKEY_CURRENT_USER, key_.c_str(), L"Process");
      RegDeleteKeyValueW(HKEY_CURRENT_USER, key_.c_str(), L"Started");
    }
    const DWORD self = GetCurrentProcessId();
    const uint64_t self_created = ProcessCreated(GetCurrentProcess());
    for (const std::wstring& name : Marks()) {
      const DWORD number = ProcessNumber(name);
      const std::wstring mark = key_ + L"\\" + name;
      const uint64_t created = Number(mark, L"Created");
      // Not a mark, or one a run is writing at this moment: neither told nor removed.
      if (!number || !created) continue;
      if (number == self && created == self_created) continue;
      if (RunLives(number, created)) continue;
      tell(Number(mark, L"Started"));
      RegDeleteKeyExW(HKEY_CURRENT_USER, mark.c_str(), 0, 0);
    }
    // Only below a key that lasts: no mark is better than an app that cannot be updated.
    HKEY key = nullptr;
    if (!self_created || !KeepProductKey(product_) ||
        RegCreateKeyExW(HKEY_CURRENT_USER, own_.c_str(), 0, nullptr, REG_OPTION_VOLATILE, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
      return lost;
    const uint64_t now = uint64_t(NowMs());
    RegSetValueExW(key, L"Started", 0, REG_QWORD, reinterpret_cast<const BYTE*>(&now), sizeof(now));
    begun_ = RegSetValueExW(key, L"Created", 0, REG_QWORD, reinterpret_cast<const BYTE*>(&self_created), sizeof(self_created)) == ERROR_SUCCESS;
    RegCloseKey(key);
    return lost;
  }
  void End() {
    if (!begun_) return;
    begun_ = false;
    RegDeleteKeyExW(HKEY_CURRENT_USER, own_.c_str(), 0, 0);
    // The key goes with its last mark. Windows refuses while another run's mark
    // is below it; a value in it is the mark of an app before 1.1.88.
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key_.c_str(), 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) return;
    DWORD values = 0;
    const bool empty = RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &values, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS && !values;
    RegCloseKey(key);
    if (empty) RegDeleteKeyExW(HKEY_CURRENT_USER, key_.c_str(), 0, 0);
  }

 private:
  static uint64_t Number(const std::wstring& key, const wchar_t* value) {
    uint64_t number = 0;
    DWORD size = sizeof(number);
    return RegGetValueW(HKEY_CURRENT_USER, key.c_str(), value, RRF_RT_REG_QWORD, nullptr, &number, &size) == ERROR_SUCCESS ? number : 0;
  }
  // A mark's name is its process number in decimal digits; 0: no mark.
  static DWORD ProcessNumber(const std::wstring& name) {
    if (name.empty() || name.size() > 10) return 0;
    uint64_t number = 0;
    for (const wchar_t c : name) {
      if (c < L'0' || c > L'9') return 0;
      number = number * 10 + uint64_t(c - L'0');
    }
    return number <= 0xffffffffull ? DWORD(number) : 0;
  }
  // The names below the key, read before any is removed.
  std::vector<std::wstring> Marks() const {
    std::vector<std::wstring> names;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key_.c_str(), 0, KEY_ENUMERATE_SUB_KEYS, &key) != ERROR_SUCCESS) return names;
    for (DWORD index = 0; names.size() < 64; ++index) {
      wchar_t name[64]{};
      DWORD length = 64;
      const LSTATUS status = RegEnumKeyExW(key, index, name, &length, nullptr, nullptr, nullptr, nullptr);
      if (status == ERROR_NO_MORE_ITEMS) break;
      if (status == ERROR_SUCCESS) names.emplace_back(name, length);
      else if (status != ERROR_MORE_DATA) break;
    }
    RegCloseKey(key);
    return names;
  }

  std::wstring product_, key_, own_;
  bool begun_ = false;
};

// What the launcher's window answers the app with. The first question starts
// the read on its own thread; a later one gets the answer.
class History {
 public:
  static History& Get() { static History history; return history; }
  // The start of the run that left its mark (RunMark::Begin).
  void SetLost(std::optional<int64_t> started) { lost_ = started; }
  std::optional<int64_t> lost() const { return lost_; }
  // No value while the log is still being read.
  std::optional<std::vector<End>> Ends() {
    if (!state_) {
      state_ = std::make_shared<State>();
      std::thread([state = state_] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        state->ends = Read(kExecutable, ReportedMs());
        state->ready.store(true, std::memory_order_release);
      }).detach();
      return std::nullopt;
    }
    if (!state_->ready.load(std::memory_order_acquire)) return std::nullopt;
    return state_->ends;
  }

 private:
  struct State {
    std::vector<End> ends;
    std::atomic<bool> ready{false};
  };
  std::shared_ptr<State> state_;
  std::optional<int64_t> lost_;
};

}  // namespace multitap::earlier_ends
