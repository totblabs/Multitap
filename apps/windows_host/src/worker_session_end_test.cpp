#include "worker_session_end.hpp"
#include <iostream>
#include <stdexcept>
#include <string>
namespace {
void require(bool ok, const char* reason) { if (!ok) throw std::runtime_error(reason); }
// Own child process that waits until it is ended.
struct Child {
  HANDLE process = nullptr;
  Child() {
    wchar_t executable[32768]{};
    const auto size = GetModuleFileNameW(nullptr, executable, 32768);
    require(size && size < 32768, "Own QA executable path unavailable");
    std::wstring command = L"\"" + std::wstring(executable) + L"\" --child";
    STARTUPINFOW startup{}; startup.cb = sizeof(startup); PROCESS_INFORMATION child{};
    require(CreateProcessW(executable, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child), "Own QA child creation failed");
    CloseHandle(child.hThread); process = child.hProcess;
  }
  ~Child() { if (WaitForSingleObject(process, 0) != WAIT_OBJECT_0) { TerminateProcess(process, 1); WaitForSingleObject(process, 5000); } CloseHandle(process); }
};
// A simulated clock: sleeping moves it on, and [at] tells when "ending" starts.
struct Model {
  std::optional<DWORD> code; uint64_t clock = 0, endsAt = UINT64_MAX; bool signedIn = false;
  int exitReads = 0, endingReads = 0, signedInReads = 0; uint64_t slept = 0; DWORD exitWait = 0;
  host::WorkerEndAccess access() {
    host::WorkerEndAccess value;
    value.exitCode = [this](DWORD ms) { ++exitReads; exitWait = ms; return code; };
    value.ending = [this] { ++endingReads; return clock >= endsAt; };
    value.signedIn = [this] { ++signedInReads; return signedIn; };
    value.now = [this] { return clock; };
    value.sleep = [this](DWORD ms) { clock += ms; slept += ms; };
    return value;
  }
};
}
int wmain(int argc, wchar_t** argv) {
  if (argc == 2 && std::wstring(argv[1]) == L"--child") { Sleep(INFINITE); return 0; }
  try {
    int passed = 0;
    // Windows ended the worker with the session, then stopped this service (a restart): nothing is reported, and the
    // channel's close tells the Broker. The wait ends as soon as the service stops, not at its limit.
    { Model model; model.code = host::windowsSessionEndExit; model.endsAt = 6000;
      const auto report = host::reportWorkerEnd(model.access());
      require(report == host::WorkerEndReport::none && host::workerEndReason(report) == nullptr, "A worker Windows ended before a restart was reported");
      require(model.clock >= 6000 && model.clock < 6100 && model.signedInReads == 0, "The wait for the service's stop did not end with it");
      require(model.exitWait == host::workerEndExitWaitMs, "The worker's exit was not waited for");
      ++passed; }
    // A sign-out: the service goes on. After the wait the client hears that nobody is signed in.
    { Model model; model.code = host::windowsSessionEndExit;
      const auto report = host::reportWorkerEnd(model.access());
      require(report == host::WorkerEndReport::noInteractiveSession && std::string(host::workerEndReason(report)) == "no_interactive_session", "A sign-out was not reported as nobody signed in");
      require(model.clock >= host::windowsSessionEndWaitMs && model.clock < host::windowsSessionEndWaitMs + 100, "A sign-out was not reported at the end of the wait");
      ++passed; }
    // Someone is signed in again after that end: it stays a failed worker.
    { Model model; model.code = host::windowsSessionEndExit; model.signedIn = true;
      require(host::reportWorkerEnd(model.access()) == host::WorkerEndReport::workerFailed, "A desktop someone is signed in to did not report the failed worker");
      ++passed; }
    // The session was stopped meanwhile (the Broker, a new session): nothing is reported.
    { Model model; model.code = host::windowsSessionEndExit; model.endsAt = 0;
      require(host::reportWorkerEnd(model.access()) == host::WorkerEndReport::none && model.slept == 0, "A stopped session was reported or waited for");
      ++passed; }
    // Any other end is a failed worker at once: a crash, a worker that still runs (its exit unknown).
    for (const std::optional<DWORD> code : {std::optional<DWORD>(1), std::optional<DWORD>(0xC0000005), std::optional<DWORD>(0), std::optional<DWORD>()}) {
      Model model; model.code = code;
      require(host::reportWorkerEnd(model.access()) == host::WorkerEndReport::workerFailed && std::string(host::workerEndReason(host::WorkerEndReport::workerFailed)) == "worker_failed", "Another worker end was not a failed worker");
      require(model.slept == 0 && model.endingReads == 0 && model.signedInReads == 0, "Another worker end waited before its report");
      ++passed; }
    // The exit code of a real process: one ended as Windows ends a session's processes, one that crashed, one that runs.
    { Child child; require(TerminateProcess(child.process, host::windowsSessionEndExit), "QA child termination failed");
      const auto code = host::heldWorkerExitCode(child.process, 5000);
      require(code && *code == host::windowsSessionEndExit, "The exit code of a process ended with the session was not read");
      ++passed; }
    { Child child; require(TerminateProcess(child.process, 7), "QA child termination failed");
      const auto code = host::heldWorkerExitCode(child.process, 5000);
      require(code && *code == 7, "The exit code of an ended process was not read");
      ++passed; }
    { Child child; const auto started = GetTickCount64();
      require(!host::heldWorkerExitCode(child.process, 100) && GetTickCount64() - started < 2000, "A running process had an exit code or was waited for too long");
      require(!host::heldWorkerExitCode(nullptr, 100) && !host::heldWorkerExitCode(INVALID_HANDLE_VALUE, 100), "No process had an exit code");
      ++passed; }
    // A command the worker's pipe refused is a pipe failure too (a track control, host-service-a #0).
    { using host::WorkerRelayCause;
      require(host::workerPipeFailed(WorkerRelayCause::pipeReadFailed) && host::workerPipeFailed(WorkerRelayCause::commandWriteFailed), "A failed worker pipe did not read the worker's exit");
      for (const auto cause : {WorkerRelayCause::unknown, WorkerRelayCause::stopRequested, WorkerRelayCause::resizeExpired, WorkerRelayCause::videoWatchdog, WorkerRelayCause::trackSendFailed, WorkerRelayCause::scopeExit})
        require(!host::workerPipeFailed(cause), "An end with the worker's pipe intact waited for the worker's exit");
      ++passed; }
    // The whole path with real time: a process Windows ended, a short wait, nobody signed in.
    { Child child; require(TerminateProcess(child.process, host::windowsSessionEndExit), "QA child termination failed");
      host::WorkerEndAccess access;
      access.exitCode = [process = child.process](DWORD ms) { return host::heldWorkerExitCode(process, ms); };
      access.ending = [] { return false; };
      access.signedIn = [] { return false; };
      const auto started = GetTickCount64();
      const auto report = host::reportWorkerEnd(access, host::workerEndExitWaitMs, 300, 20);
      const auto elapsed = GetTickCount64() - started;
      require(report == host::WorkerEndReport::noInteractiveSession && elapsed >= 280 && elapsed < 3000, "The real wait after a session's end did not end with its report");
      ++passed; }
    std::cout << "{\"cases\":" << passed << "}\n";
    return 0;
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
