// worker-commands-v1 and scale-beside-v1 (worker_commands.hpp), on the product's own pipe: a session worker that takes
// no command for a while holds nobody but the queue's own thread. The way it was before is run beside it, so this
// test is known to see the fault it is for (the field case of 2026-12-19: 2.8 s without a picture).
#include "pipe_packet.hpp"
#include "worker_commands.hpp"
#include <algorithm>
#include <future>
#include <iostream>
#include <stdexcept>
#include <vector>
using namespace host;
using namespace std::chrono_literals;
namespace {
std::atomic<int> checks{0};
void require(bool ok, const std::string& message) { if (!ok) throw std::runtime_error(message); ++checks; }
int64_t since(std::chrono::steady_clock::time_point began) { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count(); }

// The service's end and the worker's end of one session pipe, with the product's sizes and flags.
struct Pipe {
  WinHandle service, worker;
  Pipe() {
    static std::atomic<int> number{0};
    const auto name = L"\\\\.\\pipe\\MultitapHost.Commands.QA." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(++number);
    service = WinHandle(CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, workerPipeOutboundBytes, workerPipeInboundBytes, 0, nullptr));
    if (service.value == INVALID_HANDLE_VALUE) throw std::runtime_error("No test pipe");
    worker = WinHandle(CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr));
    if (worker.value == INVALID_HANDLE_VALUE) throw std::runtime_error("No worker end");
  }
};
std::string input(int n) { return "{\"type\":\"input\",\"n\":" + std::to_string(n) + ",\"pad\":\"" + std::string(200, 'x') + "\"}"; }

struct Seen { int64_t longestPassMs = 0, longestInputMs = 0; int read = 0; bool ordered = true; std::vector<uint64_t> held; };
// One session: the input thread sends four inputs of 250 bytes every 10 ms, the relay hands a picture on every 10 ms
// and sends a command with each, and the worker takes nothing between 200 ms and `stallMs` later.
Seen session(bool queued, int64_t stallMs) {
  Pipe pipe; Seen seen; std::mutex heldLock, writeMutex; std::atomic<bool> stopped{false}, sent{false};
  std::atomic<int> expected{0};
  std::shared_ptr<WorkerCommandQueue> queue;
  const auto write = [&](const std::string& line, const std::atomic<bool>& ended, std::chrono::milliseconds patience) { return pipePacket(pipe.service.value, true, {line.begin(), line.end()}, ended, writeMutex, nullptr, patience); };
  if (queued) queue = std::make_shared<WorkerCommandQueue>(WorkerCommandQueue::Hooks{
    [&](const std::string& line, const std::atomic<bool>& ended) { return write(line, ended, WorkerCommandQueue::patience); },
    [&](uint64_t ms, size_t) { std::lock_guard lock(heldLock); seen.held.push_back(ms); }, {}});
  const auto command = [&](const std::string& line) { return queue ? queue->send(line) : write(line, stopped, 5s); };
  const auto began = std::chrono::steady_clock::now();
  std::thread worker([&] {
    int last = -1; std::atomic<bool> never{false}; bool stalled = false;
    for (;;) {
      if (!stalled && since(began) >= 200) { stalled = true; std::this_thread::sleep_for(std::chrono::milliseconds(stallMs)); }
      if (sent && seen.read >= expected) return;
      bool text = false; std::vector<uint8_t> bytes;
      if (!readPipePacket(pipe.worker.value, text, bytes, never, 3s)) return;
      ++seen.read;
      const std::string line(bytes.begin(), bytes.end());
      if (line.rfind("{\"type\":\"input\",\"n\":", 0) == 0) { const int n = std::stoi(line.substr(20)); if (n <= last) seen.ordered = false; last = n; }
    }
  });
  std::thread hands([&] {
    for (int n = 0; since(began) < 1000 + stallMs;) {
      for (int four = 0; four < 4; ++four, ++n) {
        const auto at = std::chrono::steady_clock::now();
        if (command(input(n))) ++expected;
        seen.longestInputMs = std::max(seen.longestInputMs, since(at));
      }
      std::this_thread::sleep_for(10ms);
    }
  });
  while (since(began) < 1000 + stallMs) {
    const auto at = std::chrono::steady_clock::now();
    if (command("{\"type\":\"stream.bitrate\"}")) ++expected;
    seen.longestPassMs = std::max(seen.longestPassMs, since(at));
    std::this_thread::sleep_for(10ms);
  }
  hands.join(); sent = true; worker.join();
  if (queue) queue->close();
  require(seen.read == expected, "The worker read " + std::to_string(seen.read) + " of " + std::to_string(expected.load()) + " commands");
  return seen;
}

void stall() {
  // 64 KiB are full after about a second. The stall stays below the old way's five seconds: past those a command was
  // left half written, and the worker read nothing sound any more.
  auto before = std::async(std::launch::async, [] { return session(false, 4000); });
  const auto now = session(true, 4000);
  const auto was = before.get();
  std::cout << "relay's longest wait: " << was.longestPassMs << " ms before, " << now.longestPassMs << " ms now; input " << was.longestInputMs << " ms before, " << now.longestInputMs << " ms now; the queue waited "
            << (now.held.empty() ? 0 : now.held.front()) << " ms" << std::endl;
  require(was.longestPassMs >= 1000, "The old way did not hold the relay: this test does not see the fault");
  require(now.longestPassMs < 200 && now.longestInputMs < 200, "A worker that takes nothing still held a sender");
  require(now.ordered, "The commands came in another order");
  require(now.held.size() == 1 && now.held.front() >= WorkerCommandQueue::heldMs, "The worker's wait was not told once");
}

void ends() {
  // The worker is gone: refused at once, told once, and nothing is taken any more.
  {
    Pipe pipe; std::mutex writeMutex; std::promise<bool> told; std::atomic<int> times{0};
    WorkerCommandQueue queue({[&](const std::string& line, const std::atomic<bool>& ended) { return pipePacket(pipe.service.value, true, {line.begin(), line.end()}, ended, writeMutex, nullptr, WorkerCommandQueue::patience); }, {},
                              [&](bool expired) { if (!times++) told.set_value(expired); }});
    pipe.worker = WinHandle();
    require(queue.send(input(1)), "The first command was refused by its sender");
    auto answer = told.get_future();
    require(answer.wait_for(2s) == std::future_status::ready && !answer.get(), "A worker that ended was not told, or told as one that hangs");
    require(!queue.send(input(2)) && !queue.send(input(3)) && times == 1 && queue.waiting() == 0, "A refused queue went on");
  }
  // The worker lives and takes nothing: refused after the patience (shortened here), told as that.
  {
    Pipe pipe; std::mutex writeMutex; std::promise<bool> told; std::atomic<int> held{0};
    WorkerCommandQueue queue({[&](const std::string& line, const std::atomic<bool>& ended) { return pipePacket(pipe.service.value, true, {line.begin(), line.end()}, ended, writeMutex, nullptr, 300ms); }, [&](uint64_t, size_t) { ++held; },
                              [&](bool expired) { told.set_value(expired); }}, 300ms);
    const auto began = std::chrono::steady_clock::now();
    for (int n = 0; n < 400; ++n) (void)queue.send(input(n));
    auto answer = told.get_future();
    require(answer.wait_for(3s) == std::future_status::ready && answer.get(), "A worker that takes nothing was not told as one that hangs");
    require(since(began) >= 300 && held == 0, "The patience was not waited, or a short wait was told as a long one");
  }
  // The end of the stream during a write that waits: prompt, and no hook.
  {
    Pipe pipe; std::mutex writeMutex; std::atomic<int> hooks{0};
    WorkerCommandQueue queue({[&](const std::string& line, const std::atomic<bool>& ended) { return pipePacket(pipe.service.value, true, {line.begin(), line.end()}, ended, writeMutex, nullptr, WorkerCommandQueue::patience); },
                              [&](uint64_t, size_t) { ++hooks; }, [&](bool) { ++hooks; }});
    for (int n = 0; n < 400; ++n) (void)queue.send(input(n));
    std::this_thread::sleep_for(100ms);
    require(queue.waiting() > 0, "The pipe took everything: nothing waits here");
    const auto began = std::chrono::steady_clock::now();
    queue.close();
    require(since(began) < 500 && hooks == 0 && !queue.send(input(1)), "The end of the stream waited for the worker");
    queue.close();  // again: nothing happens
  }
  // More than the limit waits: the same as a worker that hangs.
  {
    std::atomic<bool> open{false}; std::atomic<int> expiredTimes{0}, otherTimes{0};
    WorkerCommandQueue queue({[&](const std::string&, const std::atomic<bool>& ended) { while (!open && !ended) std::this_thread::sleep_for(1ms); return true; }, {}, [&](bool expired) { ++(expired ? expiredTimes : otherTimes); }});
    const std::string large(1024 * 1024, 'x'); int taken = 0;
    while (taken < 64 && queue.send(large)) ++taken;
    require(taken >= 8 && taken <= 9 && expiredTimes == 1 && otherTimes == 0, "The limit is not the one it says, or it was not told once");
    open = true;
  }
  // A write that throws is a refusal, not the process's end.
  {
    std::promise<bool> told;
    WorkerCommandQueue queue({[](const std::string&, const std::atomic<bool>&) -> bool { throw std::runtime_error("no"); }, {}, [&](bool expired) { told.set_value(expired); }});
    (void)queue.send("x"); auto answer = told.get_future();
    require(answer.wait_for(2s) == std::future_status::ready && !answer.get(), "A write that threw was not told");
  }
}

// The clipboard's pieces of a file (about 60 KB each) while the worker takes nothing for a while.
std::string piece(int n) { return "{\"type\":\"clip.packet\",\"n\":" + std::to_string(n) + ",\"pad\":\"" + std::string(60000, 'y') + "\"}"; }
// What the worker reads, one line for each whole command; it ends at something that is none, or after `quiet`.
std::vector<std::string> taken(Pipe& pipe, std::chrono::milliseconds quiet) {
  std::vector<std::string> lines; std::atomic<bool> never{false}; bool text = false; std::vector<uint8_t> bytes;
  while (readPipePacket(pipe.worker.value, text, bytes, never, quiet)) {
    std::string line(bytes.begin(), bytes.end());
    if (!text || line.rfind("{\"type\":", 0) != 0 || line.back() != '}' || line.find('\0') != std::string::npos) { lines.push_back("broken"); break; }
    lines.push_back(line.substr(0, line.find(",\"pad\"")));
  }
  return lines;
}
void pieces() {
  // As it was: a writer of its own with a patience of its own (shortened here). The piece stays half written in front
  // of every command after it, and the worker's session ended on what it read.
  {
    Pipe pipe; std::mutex writeMutex; std::atomic<bool> stopped{false};
    const auto write = [&](const std::string& line) { return pipePacket(pipe.service.value, true, {line.begin(), line.end()}, stopped, writeMutex, nullptr, 300ms); };
    for (int n = 0; n < 80; ++n) require(write(input(n)), "20 KB did not fit an empty pipe");
    require(!write(piece(0)), "A piece fitted a pipe without room");
    auto read = std::async(std::launch::async, [&] { return taken(pipe, 700ms); });
    for (int n = 80; n < 500; ++n) (void)write(input(n));
    const auto lines = read.get();
    require(std::find(lines.begin(), lines.end(), "{\"type\":\"input\",\"n\":80") == lines.end(), "The old way kept its commands whole: this test does not see the fault");
  }
  // Now: 40 pieces while the worker stands still, then reads again. Everything arrives whole and in order, the pieces'
  // sender waited, and nobody else did.
  {
    Pipe pipe; std::mutex writeMutex; std::atomic<int> put{0}; std::atomic<bool> never{false};
    WorkerCommandQueue queue({[&](const std::string& line, const std::atomic<bool>& ended) { return pipePacket(pipe.service.value, true, {line.begin(), line.end()}, ended, writeMutex, nullptr, WorkerCommandQueue::patience); }, {}, {}});
    std::thread clipboard([&] { for (int n = 0; n < 40; ++n) if (queue.sendPaced(piece(n), [&] { return never.load(); })) ++put; });
    int64_t longest = 0; int sent = 0;
    for (const auto began = std::chrono::steady_clock::now(); since(began) < 1000; std::this_thread::sleep_for(5ms)) { const auto at = std::chrono::steady_clock::now(); if (queue.send(input(sent))) ++sent; longest = std::max(longest, since(at)); }
    require(put <= 3, "The pieces did not wait for the worker: " + std::to_string(put.load()) + " were put down");
    require(longest < 200, "An input waited behind the clipboard's pieces");
    const auto lines = taken(pipe, 700ms);
    clipboard.join();
    int inputs = 0, files = 0; bool ordered = true;
    for (const auto& line : lines) {
      if (line == "{\"type\":\"input\",\"n\":" + std::to_string(inputs)) ++inputs;
      else if (line == "{\"type\":\"clip.packet\",\"n\":" + std::to_string(files)) ++files;
      else ordered = false;
    }
    require(ordered && inputs == sent && files == 40 && put == 40, "The worker read " + std::to_string(inputs) + " of " + std::to_string(sent) + " inputs and " + std::to_string(files) + " of 40 pieces");
  }
  // The session ends while a piece waits: at its stop it is put down at once, at the queue's end it is refused.
  for (const bool stop : {true, false}) {
    Pipe pipe; std::mutex writeMutex; std::atomic<bool> stopping{false}; std::atomic<int> refused{0}, put{0};
    WorkerCommandQueue queue({[&](const std::string& line, const std::atomic<bool>& ended) { return pipePacket(pipe.service.value, true, {line.begin(), line.end()}, ended, writeMutex, nullptr, WorkerCommandQueue::patience); }, {}, {}});
    std::thread clipboard([&] { for (int n = 0; n < 5; ++n) ++(queue.sendPaced(piece(n), [&] { return stopping.load(); }) ? put : refused); });
    std::this_thread::sleep_for(300ms);
    const int before = put; const auto began = std::chrono::steady_clock::now();
    if (stop) stopping = true; else queue.close();
    clipboard.join();
    require(before <= 3 && since(began) < 300 && (stop ? put == 5 : put == before && refused == 5 - before), "The session's end waited for the clipboard");
  }
}

void beside() {
  std::vector<int> done; std::atomic<uint32_t> slow{0}; std::atomic<int> slows{0};
  {
    BesideLoop loop([&](uint32_t ms) { slow = ms; ++slows; });
    loop.settle();  // nothing runs: nothing to wait for
    const auto began = std::chrono::steady_clock::now();
    loop.run([&] { std::this_thread::sleep_for(700ms); done.push_back(1); });
    loop.run([&] { done.push_back(2); throw std::runtime_error("no"); });
    require(since(began) < 200, "The worker's loop waited for the scale");
    loop.settle();
    require(since(began) >= 690 && done == std::vector<int>{1, 2}, "settle came back before the work was done, or it ran in another order");
    require(slows == 1 && slow >= 690, "The slow piece was not told, or a quick one was");
    loop.run([&] { std::this_thread::sleep_for(100ms); done.push_back(3); });
    loop.run([&] { done.push_back(4); });
  }
  require(done == std::vector<int>{1, 2, 3, 4}, "Its end dropped work that waited (a scale to be put back)");
}

// What the hand-over to the queue's thread costs an input, beside writing it directly. Told, not judged: the machine's.
void cost() {
  const auto run = [](bool queued) {
    Pipe pipe; std::mutex writeMutex; std::atomic<bool> stopped{false}; std::vector<double> us; LARGE_INTEGER rate; QueryPerformanceFrequency(&rate);
    std::unique_ptr<WorkerCommandQueue> queue;
    if (queued) queue = std::make_unique<WorkerCommandQueue>(WorkerCommandQueue::Hooks{[&](const std::string& line, const std::atomic<bool>& ended) { return pipePacket(pipe.service.value, true, {line.begin(), line.end()}, ended, writeMutex); }, {}, {}});
    for (int n = 0; n < 400; ++n) {
      LARGE_INTEGER began, ended; const auto line = input(n); bool text = false; std::vector<uint8_t> bytes;
      QueryPerformanceCounter(&began);
      if (queue) (void)queue->send(line); else (void)pipePacket(pipe.service.value, true, {line.begin(), line.end()}, stopped, writeMutex);
      if (!readPipePacket(pipe.worker.value, text, bytes, stopped, 2s)) throw std::runtime_error("A command was lost");
      QueryPerformanceCounter(&ended); us.push_back(double(ended.QuadPart - began.QuadPart) * 1e6 / double(rate.QuadPart));
      std::this_thread::sleep_for(1ms);
    }
    std::sort(us.begin(), us.end()); return std::pair{us[us.size() / 2], us[us.size() * 95 / 100]};
  };
  const auto direct = run(false), queued = run(true);
  std::cout << "one command, us (middle, 95%): direct " << int(direct.first) << ", " << int(direct.second) << "; queued " << int(queued.first) << ", " << int(queued.second) << std::endl;
}
}
void codes() {
  require(slowCommandCode("input") == 1 && slowCommandCode("input.reset") == 2 && slowCommandCode("clip.packet") == 3 && slowCommandCode("stream.recover") == 7 && slowCommandCode("cursor.echo") == 9 && slowCommandCode("stream.decoder") == 10, "A command's number changed");
  for (const char* type : {"session.start", "session.stop", "stream.resize", "stream.tracks.resize", "worker.probe", "worker.v2.start"}) require(slowCommandCode(type) == 0, std::string("A command that may take long is told as slow: ") + type);
  require(slowCommandRecord(1, 2838) == ((1u << 24) | 2838u) && slowCommandRecord(3, 1ull << 40) == ((3u << 24) | 0xffffffu), "The record does not keep its code or its time");
}
int main() {
  try {
    codes(); ends(); pieces(); beside(); cost(); stall();
    std::cout << "worker commands: " << checks << " checks passed" << std::endl; return 0;
  } catch (const std::exception& error) { std::cerr << "FAILED: " << error.what() << std::endl; return 1; }
}
