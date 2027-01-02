#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstdint>
#include <cstring>

namespace host {
// Takes a capture's packet out of the memory Windows lent for it. While a sound device goes away, Windows (AudioSes.dll) can
// give that memory back on a thread of its own although IAudioCaptureClient::GetBuffer has just handed it out, and reading it
// then ends the process (seen under page heap, 2027-01-02, run 53242105415). Only a read of that very packet is caught: any
// other fault goes on to where it belongs.
inline int unreadableSound(const EXCEPTION_POINTERS* about, const void* from, size_t bytes) noexcept {
  const EXCEPTION_RECORD* record = about->ExceptionRecord;
  if ((record->ExceptionCode != EXCEPTION_ACCESS_VIOLATION && record->ExceptionCode != EXCEPTION_IN_PAGE_ERROR) || record->NumberParameters < 2 || record->ExceptionInformation[0] != 0) return EXCEPTION_CONTINUE_SEARCH;
  const uintptr_t at = record->ExceptionInformation[1], begin = reinterpret_cast<uintptr_t>(from);
  return at >= begin && at - begin < bytes ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}
// False: the packet is not there any more; what was copied of it is not to be used.
inline bool copySound(void* to, const void* from, size_t bytes) noexcept {
  __try { std::memcpy(to, from, bytes); return true; }
  __except (unreadableSound(GetExceptionInformation(), from, bytes)) { return false; }
}
}
