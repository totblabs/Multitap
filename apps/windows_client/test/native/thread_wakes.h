#pragma once
// What the threads of this process cost that only look whether there is something to do: how often Windows let them onto
// a processor (its own count of context switches, which on a busy machine has some that the thread did not ask for), and
// for how long.
#include <windows.h>
#include <winternl.h>
#include <intrin.h>
#include <chrono>
#include <cstdint>
#include <map>
#include <set>
#include <vector>

struct ThreadWakes {
  // Per thread id, since the thread began. Empty: Windows did not say.
  static std::map<DWORD, uint32_t> Now() {
    using Query = NTSTATUS(NTAPI*)(SYSTEM_INFORMATION_CLASS, void*, ULONG, ULONG*);
    static const auto query = reinterpret_cast<Query>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation")));
    std::map<DWORD, uint32_t> counts; std::vector<uint8_t> bytes(1u << 20); ULONG size = 0; NTSTATUS status = -1;
    for (int tries = 0; query && tries < 8 && (status = query(SystemProcessInformation, bytes.data(), ULONG(bytes.size()), &size)) != 0; ++tries) bytes.resize(bytes.size() * 2);
    if (status != 0) return counts;
    for (size_t at = 0;;) {
      const auto* process = reinterpret_cast<const SYSTEM_PROCESS_INFORMATION*>(bytes.data() + at);
      if (DWORD(reinterpret_cast<uintptr_t>(process->UniqueProcessId)) == GetCurrentProcessId()) {
        const auto* threads = reinterpret_cast<const SYSTEM_THREAD_INFORMATION*>(process + 1);
        // (Reserved3 is the count of context switches.)
        for (ULONG n = 0; n < process->NumberOfThreads; ++n) counts[DWORD(reinterpret_cast<uintptr_t>(threads[n].ClientId.UniqueThread))] = threads[n].Reserved3;
        return counts;
      }
      if (!process->NextEntryOffset) return counts;
      at += process->NextEntryOffset;
    }
  }
  static std::set<DWORD> Threads() { std::set<DWORD> ids; for (const auto& [id, count] : Now()) ids.insert(id); return ids; }

  // In a second; wakes negative: Windows did not say.
  struct Rate { double wakes = -1, processorMs = 0; };
  // Of the threads that are not among `others`, over `ms`.
  static Rate Of(const std::set<DWORD>& others, DWORD ms) {
    const auto cycles = [&](const std::map<DWORD, uint32_t>& ids) {
      ULONG64 sum = 0;
      for (const auto& [id, count] : ids) if (!others.count(id)) if (const HANDLE thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, id)) { ULONG64 of = 0; if (QueryThreadCycleTime(thread, &of)) sum += of; CloseHandle(thread); }
      return sum;
    };
    const auto before = Now(); const uint64_t spent = cycles(before), clock = __rdtsc(); const auto began = std::chrono::steady_clock::now();
    Sleep(ms);
    const auto after = Now(); const uint64_t used = cycles(before) - spent, passed = __rdtsc() - clock;
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    Rate rate; if (before.empty() || after.empty() || !passed) return rate;
    double wakes = 0; for (const auto& [id, count] : before) if (const auto then = after.find(id); !others.count(id) && then != after.end()) wakes += then->second - count;
    rate.wakes = wakes / seconds; rate.processorMs = double(used) / double(passed) * 1000;
    return rate;
  }
};
