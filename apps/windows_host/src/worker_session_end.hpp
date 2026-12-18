#pragma once
#include "worker_relay_diagnostic.hpp"
#include <windows.h>
#include <cstdint>
#include <functional>
#include <optional>

namespace host {
// windows-session-end: how a stream worker that ended with nobody asking is
// reported when Windows ended it together with the user's session.
//
// Windows ends what is left of a session's processes with DBG_TERMINATE_PROCESS
// when the session ends: a restart, a shut down, a sign-out. Field 2026-12-13
// (pve-172, connection 806): a restart from the desktop's Start menu ended the
// worker so 6 s before this service was stopped. The session was reported as a
// failed worker at once, and the client said the Host could not prepare the
// screen instead of waiting for Windows to come back.
//
// Such a worker is not reported at once. A restart or a shut down stops this
// service within seconds: its channel's close (host-closing-v1, service_stopping)
// ends the session as a Host loss, and the client waits for the desktop and
// connects again. A stop of the session meanwhile needs no report either. A
// sign-out leaves the service running: after the wait the client hears that
// nobody is signed in (no_interactive_session, which offers the Console). Any
// other end, and a desktop someone is signed in to again, stays a failed worker.
inline constexpr DWORD windowsSessionEndExit = 0x40010004;   // DBG_TERMINATE_PROCESS
// The worker's pipe ends while Windows tears the process down; its exit was
// observed 2 ms later in the field.
inline constexpr DWORD workerEndExitWaitMs = 1000;
// Under the 15 s the client waits for a picture or an answer; the field's
// restarts stopped this service 5 and 6 s after the worker.
inline constexpr DWORD windowsSessionEndWaitMs = 10000;

enum class WorkerEndReport { workerFailed, noInteractiveSession, none };
// The stream.unavailable reason; nullptr: nothing is sent.
inline const char* workerEndReason(WorkerEndReport report) noexcept {
  return report == WorkerEndReport::workerFailed ? "worker_failed" : report == WorkerEndReport::noInteractiveSession ? "no_interactive_session" : nullptr;
}
struct WorkerEndAccess {
  // The worker's exit code once it has ended, waiting at most the given time;
  // nothing while it runs or when it cannot be read.
  std::function<std::optional<DWORD>(DWORD)> exitCode;
  // This service is being stopped (its channel closes next) or this session was stopped meanwhile.
  std::function<bool()> ending;
  // Someone is signed in to an unlocked session of this desktop.
  std::function<bool()> signedIn;
  std::function<uint64_t()> now = [] { return GetTickCount64(); };
  std::function<void(DWORD)> sleep = [](DWORD ms) { Sleep(ms); };
};
inline WorkerEndReport reportWorkerEnd(const WorkerEndAccess& access, DWORD exitWaitMs = workerEndExitWaitMs,
    DWORD endWaitMs = windowsSessionEndWaitMs, DWORD pollMs = 50) {
  const auto code = access.exitCode(exitWaitMs);
  if (!code || *code != windowsSessionEndExit) return WorkerEndReport::workerFailed;
  for (const auto until = access.now() + endWaitMs;;) {
    if (access.ending()) return WorkerEndReport::none;
    if (access.now() >= until) break;
    access.sleep(pollMs);
  }
  return access.signedIn() ? WorkerEndReport::workerFailed : WorkerEndReport::noInteractiveSession;
}
// The exit code of a held worker process, waiting at most [ms] for its end.
inline std::optional<DWORD> heldWorkerExitCode(HANDLE process, DWORD ms) noexcept {
  DWORD code = 0;
  if (!process || process == INVALID_HANDLE_VALUE || WaitForSingleObject(process, ms) != WAIT_OBJECT_0 || !GetExitCodeProcess(process, &code)) return std::nullopt;
  return code;
}
// The relay ended because the worker's pipe failed (a read, or a command written to it): the worker may have
// ended, so its exit code is read. Any other end leaves a running worker and is a failed worker at once.
inline bool workerPipeFailed(WorkerRelayCause cause) noexcept {
  return cause == WorkerRelayCause::pipeReadFailed || cause == WorkerRelayCause::commandWriteFailed;
}
}
