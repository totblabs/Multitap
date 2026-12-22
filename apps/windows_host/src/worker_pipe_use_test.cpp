// pipe-withdrawn-v1 (worker_pipe_use.hpp), on the product's own pipe: once the owner of a stream's worker pipe closes
// it, no other thread of the service has its handle. The way it was before (an atomic that the owner clears) is run
// beside it, so this test is known to see the fault it is for.
#include "pipe_packet.hpp"
#include "worker_pipe_use.hpp"
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
using namespace host;
using namespace std::chrono_literals;
namespace {
std::atomic<int> checks{0};
void require(bool ok, const std::string& message) { if (!ok) throw std::runtime_error(message); ++checks; }
int64_t since(std::chrono::steady_clock::time_point began) { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count(); }
bool waitFor(const std::atomic<bool>& flag, std::chrono::milliseconds limit) { const auto began = std::chrono::steady_clock::now(); while (!flag && std::chrono::steady_clock::now() - began < limit) std::this_thread::sleep_for(1ms); return flag; }

// The service's end and the worker's end of one session pipe, with the product's sizes and flags. Like UserWorker it
// closes the service's end when it goes.
struct Pipe {
  WinHandle service, worker;
  Pipe() {
    static std::atomic<int> number{0};
    const auto name = L"\\\\.\\pipe\\MultitapHost.PipeUse.QA." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(++number);
    service = WinHandle(CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, workerPipeOutboundBytes, workerPipeInboundBytes, 0, nullptr));
    if (service.value == INVALID_HANDLE_VALUE) throw std::runtime_error("No test pipe");
    worker = WinHandle(CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr));
    if (worker.value == INVALID_HANDLE_VALUE) throw std::runtime_error("No worker end");
  }
};
// A thread of a test. It is let go of and joined on every way out, so a check that fails is told (a thread left
// running would end the program without a word).
struct Thread {
  std::function<void()> letGo; std::thread thread;
  template <class Run> Thread(std::function<void()> go, Run&& run) : letGo(std::move(go)), thread(std::forward<Run>(run)) {}
  void join() { if (thread.joinable()) thread.join(); }
  ~Thread() { if (letGo) letGo(); join(); }
};
bool names(HANDLE handle) { DWORD flags = 0; return GetHandleInformation(handle, &flags) != FALSE; }
std::vector<uint8_t> packet(size_t size) { return std::vector<uint8_t>(size, uint8_t('x')); }
// Writes until the worker's side holds all it can: the next write waits for a worker that reads nothing.
void fill(Pipe& pipe) {
  std::mutex writing; std::atomic<bool> stopped{false};
  for (int i = 0; i < 64; ++i) if (!pipePacket(pipe.service.value, true, packet(16000), stopped, writing, nullptr, 50ms)) return;
  throw std::runtime_error("The test pipe never filled");
}

void plain() {
  WorkerPipeUse use; bool called = false;
  require(!use.open() && !use.use([&](HANDLE) { called = true; }) && !called, "A pipe was handed out before any was published");
  {
    Pipe pipe; WorkerPipeUse::Published published(use, pipe.service.value);
    std::mutex writing; std::atomic<bool> stopped{false}; HANDLE seen = nullptr; bool written = false;
    require(use.open() && use.use([&](HANDLE handle) { seen = handle; const std::string line = "{\"type\":\"input\"}"; written = pipePacket(handle, true, {line.begin(), line.end()}, stopped, writing); }), "The published pipe was not handed out");
    bool text = false; std::vector<uint8_t> bytes;
    require(seen == pipe.service.value && written && readPipePacket(pipe.worker.value, text, bytes, stopped, 2s) && text && std::string(bytes.begin(), bytes.end()) == "{\"type\":\"input\"}", "A command written through the published pipe did not reach the worker");
    published.withdraw();
    require(!use.open() && !use.use([&](HANDLE) { called = true; }) && !called, "A withdrawn pipe was handed out");
    published.withdraw();
    require(!use.open(), "A second withdrawal brought the pipe back");
    require(names(pipe.service.value), "The withdrawal closed the owner's handle");
  }
  // The next session of the same service.
  Pipe next; WorkerPipeUse::Published published(use, next.service.value); HANDLE seen = nullptr;
  require(use.use([&](HANDLE handle) { seen = handle; }) && seen == next.service.value, "The next session's pipe was not handed out");
}

// The stream's start as the product has it: the owner, what it published, and an exception past both.
void failedStart() {
  WorkerPipeUse use; bool handed = false;
  try {
    Pipe pipe; WorkerPipeUse::Published published(use, pipe.service.value);
    require(use.open(), "The pipe of a starting stream was not published");
    throw std::logic_error("the start failed");
  } catch (const std::logic_error&) {
    // Here the product stops the channels of the stream that never began; its worker's exit was waited for above.
    require(!use.open() && !use.use([&](HANDLE) { handed = true; }) && !handed, "After a failed start the closed pipe's handle was handed out");
  }
  // The way it was: the same scope left the closed handle's number behind for those seconds.
  std::atomic<HANDLE> before{nullptr}; bool stale = false;
  try {
    Pipe pipe; before = pipe.service.value;
    throw std::logic_error("the start failed");
  } catch (const std::logic_error&) {
    const auto handle = before.load(); stale = handle && !names(handle); before = nullptr;
  }
  require(stale, "The way it was left no closed handle behind: this test does not see the fault it is for");
}

// A thread that has the handle keeps the owner from closing it; one that comes meanwhile finds nothing and is not held.
void waits() {
  WorkerPipeUse use; std::atomic<bool> inside{false}, release{false}, withdrawn{false}; bool namedAtEnd = false;
  auto pipe = std::make_unique<Pipe>(); auto published = std::make_unique<WorkerPipeUse::Published>(use, pipe->service.value);
  const auto letGo = [&] { release = true; };
  Thread user(letGo, [&] { (void)use.use([&](HANDLE handle) { inside = true; while (!release) std::this_thread::sleep_for(1ms); namedAtEnd = names(handle); }); });
  require(waitFor(inside, 2s), "The user never got the pipe");
  Thread owner(letGo, [&] { published.reset(); withdrawn = true; pipe.reset(); });
  std::this_thread::sleep_for(150ms);
  require(!withdrawn, "The owner closed the pipe while a thread still had its handle");
  const auto began = std::chrono::steady_clock::now(); bool handed = false;
  require(!use.open() && !use.use([&](HANDLE) { handed = true; }) && !handed && since(began) < 100, "A use that came during the withdrawal got the pipe or was held");
  release = true; user.join(); owner.join();
  require(withdrawn && namedAtEnd, "The handle was not the pipe's own until its user ended");

  // The way it was: the user read the handle, the owner cleared it and closed.
  std::atomic<HANDLE> before{nullptr}; std::atomic<bool> took{false}, closed{false}; bool namedBefore = true;
  auto old = std::make_unique<Pipe>(); before = old->service.value;
  Thread oldUser([&] { closed = true; }, [&] { const auto handle = before.load(); took = true; while (!closed) std::this_thread::sleep_for(1ms); namedBefore = names(handle); });
  require(waitFor(took, 2s), "The old user never read the handle");
  before = nullptr; old.reset(); closed = true; oldUser.join();
  require(!namedBefore, "The way it was kept the handle for its user: this test does not see the fault it is for");
}

// A write that waits for a worker which takes nothing does not keep the owner for its patience (5 s in the product).
void blockedWrite() {
  WorkerPipeUse use; Pipe pipe; fill(pipe);
  std::mutex writing; std::atomic<bool> stopped{false}, began{false}; bool written = true;
  auto published = std::make_unique<WorkerPipeUse::Published>(use, pipe.service.value);
  Thread user([&] { stopped = true; }, [&] { (void)use.use([&](HANDLE handle) { began = true; written = pipePacket(handle, true, packet(60000), stopped, writing); }); });
  require(waitFor(began, 2s), "The writer never got the pipe");
  std::this_thread::sleep_for(200ms);
  const auto at = std::chrono::steady_clock::now(); published.reset(); const auto took = since(at);
  user.join();
  require(!written && took < 1000, "A write that waited in the pipe held its owner for " + std::to_string(took) + " ms");
  std::cout << "a waiting write let go of the pipe in " << took << " ms" << std::endl;
}

// The user has the handle but begins its write only after the withdrawal's first cancel: a later one ends it.
void lateWrite() {
  WorkerPipeUse use; Pipe pipe; fill(pipe);
  std::mutex writing; std::atomic<bool> stopped{false}, inside{false}, go{false}, withdrawn{false}; bool written = true;
  auto published = std::make_unique<WorkerPipeUse::Published>(use, pipe.service.value);
  const auto letGo = [&] { stopped = true; go = true; };
  Thread user(letGo, [&] { (void)use.use([&](HANDLE handle) { inside = true; while (!go) std::this_thread::sleep_for(1ms); written = pipePacket(handle, true, packet(60000), stopped, writing); }); });
  require(waitFor(inside, 2s), "The writer never got the pipe");
  Thread owner(letGo, [&] { published.reset(); withdrawn = true; });
  std::this_thread::sleep_for(150ms);
  require(!withdrawn, "The owner did not wait for a user that had not written yet");
  const auto at = std::chrono::steady_clock::now(); go = true; owner.join(); const auto took = since(at); user.join();
  require(!written && took < 1000, "A write begun after the first cancel held its owner for " + std::to_string(took) + " ms");
}

// Many sessions one after the other while four threads use whatever pipe is there. `guarded`: through WorkerPipeUse;
// otherwise the way it was. Returns how often a user stood in a session that its owner had already ended.
struct Mixed { uint64_t uses = 0, sessions = 0, late = 0; };
Mixed mixed(bool guarded, std::chrono::milliseconds length) {
  WorkerPipeUse use; std::atomic<HANDLE> before{nullptr};
  // Odd: the session whose pipe is published is open. Even: its owner is past the withdrawal and closes it.
  std::atomic<uint64_t> state{0}, uses{0}, late{0}; std::atomic<bool> ended{false};
  const auto work = [&](HANDLE handle) {
    const auto first = state.load();
    if (uses.fetch_add(1) % 64 == 0) std::this_thread::yield();
    const bool named = names(handle); const auto last = state.load();
    if (!(first & 1) || last != first || !named) ++late;
  };
  std::vector<std::unique_ptr<Thread>> users;
  for (int i = 0; i < 4; ++i) users.push_back(std::make_unique<Thread>([&] { ended = true; }, [&] {
    while (!ended) {
      if (guarded) (void)use.use(work);
      else if (const auto handle = before.load()) work(handle);
    }
  }));
  Mixed out; const auto began = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - began < length) {
    Pipe pipe;
    if (guarded) {
      state.fetch_add(1);
      { WorkerPipeUse::Published published(use, pipe.service.value); std::this_thread::sleep_for(1ms); }
      state.fetch_add(1);
    } else {
      // A user that read the handle before the clearing and still works with it afterwards is what gets counted.
      state.fetch_add(1); before = pipe.service.value; std::this_thread::sleep_for(1ms); before = nullptr; state.fetch_add(1);
    }
    ++out.sessions;
  }
  ended = true; for (auto& user : users) user->join();
  out.uses = uses; out.late = late; return out;
}
void many() {
  const auto guarded = mixed(true, 1500ms);
  require(guarded.sessions >= 20 && guarded.uses >= 2000, "The mixed run did too little to tell: " + std::to_string(guarded.sessions) + " sessions, " + std::to_string(guarded.uses) + " uses");
  require(guarded.late == 0, std::to_string(guarded.late) + " uses stood in a session whose owner had ended it");
  const auto before = mixed(false, 1500ms);
  std::cout << "mixed: " << guarded.sessions << " sessions and " << guarded.uses << " uses, none past its session; the way it was: " << before.late << " of " << before.uses << " past theirs" << std::endl;
}
}
int main() {
  try {
    plain(); failedStart(); waits(); blockedWrite(); lateWrite(); many();
    std::cout << "worker pipe use: " << checks << " checks passed" << std::endl; return 0;
  } catch (const std::exception& error) { std::cerr << "FAILED: " << error.what() << std::endl; return 1; }
}
