#pragma once
// hostAction 314 stage 2 (crash-place-v1): the way a crashed worker had taken to the place where it crashed. Windows' own
// record (crash_report.hpp) names one place, and that is often a file of Windows that was only handed something broken.
// A worker of the service gets one page of memory shared with it. When something goes wrong that nobody takes, the
// failing thread writes the places it came from there, as numbers, and the service reads them when the process is gone.
//   win32                  the exception code; 0xC0000409 where the program ended itself (an exception nobody took)
//   items                  how many places are known, the place of the crash itself first
//   cause                  how the list ends: 0 at the thread's beginning, 1 there are more, 2 the stack was broken there
//   dropped                places left out: an exception nobody took walks through the C++ runtime and Windows first
//   frame                  the number of the first place in this row, from 0: a row holds four
//   module1..4, offset1..4 the file (its place in crashModules from 1, 0 another one) and how far into it. All but the
//                          first place are where a call would have come back to. 0 and 0: code that is in no file
//
// What runs in the failing thread allocates nothing, takes no lock of this program, and uses little of the stack (it may
// be used up): all its room is made ready before. It changes nothing about the end: the filter that was there before is
// asked, Windows writes its own record, and the process ends with the same code. Not seen here: a process that Windows
// ends at once (a stack cookie, a control flow check), and a thread that ran on in a file that had been unloaded (no
// places came from one in any trial); stage 1 has those, the last with `missing`.
#include "crash_report.hpp"
#include <array>
#include <csignal>
#include <cstring>

namespace host {
inline constexpr size_t crashFramesMost = 12, crashFramesPerRow = 4;
struct CrashFrame { uint32_t module = 0, offset = 0; bool operator==(const CrashFrame&) const = default; };
enum class CrashWalkEnd : uint32_t { beginning = 0, more = 1, broken = 2 };
// The page. Both sides are the same program file, so its form needs no number.
struct CrashPage {
  volatile LONG state;  // 0 nothing happened, 1 being written, 2 whole
  uint32_t code, end, count, left, micros;
  CrashFrame frames[crashFramesMost];
};
struct CrashStack {
  uint32_t code = 0, left = 0; CrashWalkEnd end = CrashWalkEnd::broken; std::vector<CrashFrame> frames;
  bool operator==(const CrashStack&) const = default;
};
// What the page says. Whoever may write it can write anything: only numbers that can be true come out. nullopt: no crash.
inline std::optional<CrashStack> crashStackOf(const CrashPage& page) {
  CrashPage copy; std::memcpy(&copy, &page, sizeof(copy));
  if ((copy.state != 1 && copy.state != 2) || !copy.code || !copy.count || copy.count > crashFramesMost || copy.end > uint32_t(CrashWalkEnd::broken)) return std::nullopt;
  CrashStack stack{copy.code, copy.left, copy.state == 2 ? CrashWalkEnd(copy.end) : CrashWalkEnd::broken, {copy.frames, copy.frames + copy.count}};
  for (auto& frame : stack.frames) if (frame.module > std::size(crashModules)) frame.module = 0;
  return stack;
}
template <class Sink> void emitCrashStack(const CrashStack& stack, Sink&& sink) noexcept {
  using Values = std::initializer_list<std::pair<const char*, int64_t>>;
  try {
    for (size_t first = 0; first < stack.frames.size(); first += crashFramesPerRow) {
      // (What is below zero is left out of the row.)
      const auto module = [&](size_t n) { return first + n < stack.frames.size() ? int64_t(stack.frames[first + n].module) : -1; };
      const auto offset = [&](size_t n) { return first + n < stack.frames.size() ? int64_t(stack.frames[first + n].offset) : -1; };
      sink(Values{{"action", crashPlaceAction}, {"stage", 2}, {"win32", stack.code}, {"cause", int64_t(stack.end)}, {"items", int64_t(stack.frames.size())}, {"dropped", stack.left ? int64_t(stack.left) : -1},
        {"frame", int64_t(first)}, {"module1", module(0)}, {"offset1", offset(0)}, {"module2", module(1)}, {"offset2", offset(1)},
        {"module3", module(2)}, {"offset3", offset(2)}, {"module4", module(3)}, {"offset4", offset(3)}, {"ok", false}});
    }
  } catch (...) {}
}

// The service's side: one page per worker. Without one (no memory) the worker runs all the same and nothing is said.
class WorkerCrashPage {
 public:
  WorkerCrashPage() noexcept : section_(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(CrashPage), nullptr)),
      page_(section_.value ? static_cast<const CrashPage*>(MapViewOfFile(section_.value, FILE_MAP_READ, 0, 0, sizeof(CrashPage))) : nullptr) {}
  ~WorkerCrashPage() { if (page_) UnmapViewOfFile(page_); }
  WorkerCrashPage(const WorkerCrashPage&) = delete; WorkerCrashPage& operator=(const WorkerCrashPage&) = delete;
  // A handle to it in that process, 0 when there is none. It goes to the worker with the service's own (worker_service_binding.hpp).
  uint64_t give(HANDLE worker) const noexcept {
    HANDLE there = nullptr;
    return page_ && DuplicateHandle(GetCurrentProcess(), section_.value, worker, &there, FILE_MAP_READ | FILE_MAP_WRITE, FALSE, 0) ? uint64_t(reinterpret_cast<uintptr_t>(there)) : 0;
  }
  const CrashPage* page() const noexcept { return page_; }
  std::optional<CrashStack> read() const { return page_ ? crashStackOf(*page_) : std::nullopt; }
 private:
  WinHandle section_; const CrashPage* page_;
};
// A worker that crashes again and again in one way, like the one that looks at the display every few seconds, says where
// once an hour: each row takes the place of another record, and hostAction 275 and stage 1 count them all.
class CrashStacksTold {
 public:
  bool news(const CrashStack& stack, uint64_t tick) {
    std::lock_guard lock(mutex_);
    std::erase_if(told_, [&](const auto& one) { return tick - one.second >= 3600000; });
    for (const auto& one : told_) if (one.first == stack) return false;
    if (told_.size() >= 16) told_.erase(told_.begin());
    told_.emplace_back(stack, tick); return true;
  }
 private:
  std::mutex mutex_; std::vector<std::pair<CrashStack, uint64_t>> told_;
};
// A worker of the service is gone: its page, and its exit code when that is known. Windows' own record comes soon.
template <class Sink> void workerCrashed(const WorkerCrashPage& page, uint32_t code, CrashStacksTold& told, uint64_t tick, Sink&& sink) {
  const auto stack = page.read();
  if (stack || processExitCrashCode(code)) askForProgramCrashes();
  if (stack && told.news(*stack, tick)) emitCrashStack(*stack, sink);
}
inline void recordWorkerCrash(const WorkerCrashPage& page, const OwnedWorkerExit& exit) {
  static auto& told = *new CrashStacksTold;
  workerCrashed(page, exit.code, told, GetTickCount64(), [](auto values) { recordHostEvent("hostAction", values); });
}

// The worker's side. Everything the failing thread needs, made ready before.
struct CrashNote {
  CrashPage* page = nullptr; LPTOP_LEVEL_EXCEPTION_FILTER before = nullptr;
  using Query = LONG(NTAPI*)(HANDLE, const void*, int, void*, SIZE_T, SIZE_T*); Query query = nullptr;
  volatile DWORD thread = 0;
  alignas(16) CONTEXT context{}; alignas(16) unsigned char name[1200]{};
};
inline CrashNote crashNote;

// The file an address lies in, asked of Windows itself: the list of loaded files has a lock that a crashed thread may hold.
inline CrashFrame crashFrameOf(uint64_t address) noexcept {
  auto& note = crashNote; MEMORY_BASIC_INFORMATION memory{}; SIZE_T used = 0;
  if (!VirtualQuery(reinterpret_cast<const void*>(address), &memory, sizeof(memory)) || memory.Type != MEM_IMAGE || memory.State != MEM_COMMIT) return {};
  const auto base = reinterpret_cast<uint64_t>(memory.AllocationBase); CrashFrame frame{0, uint32_t(address - base)};
  struct Text { USHORT length, most; const wchar_t* letters; };
  if (note.query && note.query(GetCurrentProcess(), memory.AllocationBase, 2 /* the mapped file's name */, note.name, sizeof(note.name), &used) >= 0) {
    const auto& text = *reinterpret_cast<const Text*>(note.name); const size_t length = text.length / sizeof(wchar_t); size_t from = length;
    while (from && text.letters[from - 1] != L'\\') --from;
    frame.module = crashModule(text.letters + from, length - from);
  }
  return frame;
}
// From `note.context` back to where the thread began. Steps like Windows' own search for a handler, which came this way
// just before. `own`: the first step is this file's own. `thrown`: the runtime's places are left out.
inline void walkCrash(CrashPage& page, bool own, bool thrown) noexcept {
  auto& context = crashNote.context; const auto* block = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
  const auto from = reinterpret_cast<uint64_t>(block->StackLimit), to = reinterpret_cast<uint64_t>(block->StackBase);
  const auto end = [&](CrashWalkEnd how) { page.end = uint32_t(how); };
  end(CrashWalkEnd::broken);
  __try {
    for (int step = 0; step < 96; ++step) {
      if (!context.Rip && step) { end(CrashWalkEnd::beginning); return; }
      const CrashFrame frame = crashFrameOf(context.Rip);
      // Only the first one may be anywhere, when a call went wrong: a place to come back to is code of a file.
      if (step && !frame.module && !frame.offset) return;
      if (step || !own) {
        if (thrown && crashModuleIsRuntime(frame.module)) ++page.left;
        else if (page.count == crashFramesMost) { end(CrashWalkEnd::more); return; }
        else { page.frames[page.count] = frame; ++page.count; }
      }
      const uint64_t stack = context.Rsp;
      if (stack < from || stack > to - sizeof(uint64_t)) return;
      uint64_t image = 0; void* data = nullptr; uint64_t established = 0;
      if (auto* const function = RtlLookupFunctionEntry(context.Rip, &image, nullptr)) RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, context.Rip, function, &context, &data, &established, nullptr);
      else { context.Rip = *reinterpret_cast<const uint64_t*>(stack); context.Rsp = stack + sizeof(uint64_t); }
      if (context.Rsp <= stack) return;
    }
    end(CrashWalkEnd::more);
  } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
// `note.context` belongs to the first thread that gets here. Another one that fails at the same moment waits for it, or
// its own end would end the process before the page is written: for a second at most, which only a busy PC needs.
inline bool beginCrashNote() noexcept {
  auto& note = crashNote; if (!note.page) return false;
  if (!InterlockedCompareExchange(&note.page->state, 1, 0)) { note.thread = GetCurrentThreadId(); return true; }
  for (const ULONGLONG until = GetTickCount64() + 1000; note.page->state == 1 && note.thread != GetCurrentThreadId() && GetTickCount64() < until;) Sleep(1);
  return false;
}
inline void writeCrashNote(uint32_t code, bool own, bool thrown) noexcept {
  auto& page = *crashNote.page; LARGE_INTEGER began{}, ended{}, second{}; QueryPerformanceCounter(&began);
  page.code = code; walkCrash(page, own, thrown);
  QueryPerformanceCounter(&ended); if (QueryPerformanceFrequency(&second)) page.micros = uint32_t((ended.QuadPart - began.QuadPart) * 1000000 / second.QuadPart);
  InterlockedExchange(&page.state, 2);
}
inline void noteCrash(const EXCEPTION_POINTERS* info) noexcept {
  if (!info || !info->ExceptionRecord || !info->ContextRecord || !beginCrashNote()) return;
  crashNote.context = *info->ContextRecord;
  constexpr DWORD thrown = 0xE06D7363;  // a C++ exception
  writeCrashNote(info->ExceptionRecord->ExceptionCode, false, info->ExceptionRecord->ExceptionCode == thrown);
}
// What nobody took.
inline LONG WINAPI crashNoteFilter(EXCEPTION_POINTERS* info) {
  noteCrash(info);
  return crashNote.before ? crashNote.before(info) : EXCEPTION_CONTINUE_SEARCH;
}
// A broken heap: Windows ends the process without asking the filter above, but not without asking here.
inline LONG CALLBACK crashNoteHeap(EXCEPTION_POINTERS* info) {
  if (info && info->ExceptionRecord && info->ExceptionRecord->ExceptionCode == DWORD(0xC0000374)) noteCrash(info);
  return EXCEPTION_CONTINUE_SEARCH;
}
// The program ends itself: an exception left a thread or a function that lets none out. abort() goes on after this.
__declspec(noinline) inline void __cdecl crashNoteAbort(int) {
  if (!beginCrashNote()) return;
  RtlCaptureContext(&crashNote.context); writeCrashNote(0xC0000409, true, true);
}
// For the rest of this process. False: that number is no page of the service; nothing was changed, and no handle closed.
inline bool noteCrashesIn(uint64_t handle) noexcept {
  const HANDLE section = reinterpret_cast<HANDLE>(uintptr_t(handle)); DWORD flags = 0;
  if (!handle || handle == UINT64_MAX || crashNote.page || !GetHandleInformation(section, &flags) || (flags & HANDLE_FLAG_INHERIT)) return false;
  auto* const page = static_cast<CrashPage*>(MapViewOfFile(section, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(CrashPage)));
  if (!page) return false;
  CloseHandle(section);
#pragma warning(suppress : 4191)
  crashNote.query = reinterpret_cast<CrashNote::Query>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryVirtualMemory"));
  crashNote.page = page;
  crashNote.before = SetUnhandledExceptionFilter(crashNoteFilter);
  (void)AddVectoredExceptionHandler(0, crashNoteHeap); (void)signal(SIGABRT, crashNoteAbort);
  return true;
}
}
