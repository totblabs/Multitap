#pragma once
// lock-console-v1, the service's side: the broker asks for the Console of this machine while Windows is locked
// (host.lock-console.open on the Host channel), the service starts the helper (lock_console.hpp) and dials a
// connection of its own for it, and passes bytes between the two without reading them. One at a time: a machine has
// one lock screen, and the broker lets one Console in. Windows, the process and the connection are given through
// LockConsoleEnvironment (lock_console_service.hpp has the real ones), so the tests run this file with fakes.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "lock_console.hpp"
#include "operational_log.hpp"
#include "support.hpp"

namespace host {
// hostAction 310: stage 1 it opened (readyMs from the request), 2 it did not (error: LockConsoleRefusal), 3 it ended
// (error: the helper's end, lock_console.hpp End, or 1000 + its bare exit code; kib: what it sent; runSeconds: how long it was open;
// cause: 1 where a key was pressed to take Windows' lock app away, 2 where the lock app's desktop had the input and it was not the lock app in front).
inline constexpr uint32_t lockConsoleAction = 310;

class LockConsoleHelper {
 public:
  virtual ~LockConsoleHelper() = default;
  virtual bool write(const uint8_t* data, size_t size) = 0;
  virtual bool read(std::vector<uint8_t>& bytes) = 0;     // waits; false: the helper is over
  virtual void close() = 0;                               // it is to end; any thread
  virtual uint32_t ended() = 0;                           // waits for its end, by force after a while; its exit code
};
class LockConsoleChannel {
 public:
  virtual ~LockConsoleChannel() = default;
  virtual bool send(const uint8_t* data, size_t size) = 0;
  virtual bool receive(std::vector<uint8_t>& bytes) = 0;  // waits; false: it is over
  virtual void finish(const std::string& reason) = 0;     // says why, and lets the other side close
  virtual void abort() = 0;                               // any thread
};
struct LockConsoleTarget { uint32_t session = 0; std::string sid; };
struct LockConsoleEnvironment {
  std::function<std::optional<LockConsoleTarget>()> locked;  // the console's session, if somebody is signed in and it is locked
  std::function<bool()> needsSas;                            // Windows asks for Ctrl+Alt+Del first, which it takes from no program
  std::function<std::shared_ptr<LockConsoleHelper>(const LockConsoleTarget&)> launch;
  std::function<std::shared_ptr<LockConsoleChannel>(const std::string& id, const std::atomic<bool>& stopped)> dial;
  std::chrono::milliseconds closing = std::chrono::seconds(3);  // how long the other side has to close
};
enum class LockConsoleRefusal : uint32_t { none = 0, notLocked = 1, helper = 2, channel = 3, sas = 4 };
inline const char* lockConsoleRefusalCode(LockConsoleRefusal why) {
  return why == LockConsoleRefusal::notLocked ? "not_locked" : why == LockConsoleRefusal::helper ? "helper_failed" : why == LockConsoleRefusal::sas ? "needs_sas" : "channel_failed";
}
// Whether the lock screen asks for Ctrl+Alt+Del before anything else: the policy decides, then the setting of the
// accounts' own window (netplwiz), and with neither a server asks and Windows 10 and 11 do not.
inline bool lockAsksForSas(std::optional<uint32_t> policyDisabled, std::optional<uint32_t> ownDisabled, bool server) {
  if (policyDisabled) return *policyDisabled == 0;
  if (server) return true;
  return ownDisabled && *ownDisabled == 0;
}
// What the page is told, by how the helper ended.
inline const char* lockConsoleReason(uint32_t exit) {
  switch (lockconsole::exitOf(exit).end.value_or(lockconsole::End::badConfig)) {
    case lockconsole::End::unlocked: return "console_unlocked";
    case lockconsole::End::scope: return "console_identity_changed";
    case lockconsole::End::protocol: return "console_protocol_error";
    case lockconsole::End::closed: return "console_transport_closed";
    default: return "console_unavailable";
  }
}

// The end as it is recorded: a program that Windows ended has no End, and its code must not read as one.
inline uint32_t lockConsoleEnd(const lockconsole::Exit& exit) { return exit.end ? uint32_t(*exit.end) : exit.bare > 0xffffffffu - 1000 ? exit.bare : exit.bare + 1000; }

class LockConsole {
 public:
  using Send = std::function<void(const std::string&)>;
  LockConsole(LockConsoleEnvironment environment, Send send) : environment_(std::move(environment)), send_(std::move(send)) {}
  ~LockConsole() { stop(); }
  LockConsole(const LockConsole&) = delete;
  LockConsole& operator=(const LockConsole&) = delete;

  // host.lock-console.open {consoleId}: answered with a connection to that Console, or with
  // host.lock-console.refused. Never waits: this is the Host channel's thread.
  void open(const Json& message) {
    const auto id = message.get("consoleId").string();
    if (id.size() != 36 || id.find_first_not_of("0123456789abcdef-") != std::string::npos) return;
    std::lock_guard lock(mutex_);
    if (final_) return;
    if (run_) run_->stop();
    auto run = std::make_shared<Run>();
    // The last one is out of the way first: its helper has the lock screen until it is gone.
    const auto last = std::make_shared<std::thread>(std::move(thread_));
    try {
      thread_ = std::thread([this, id, run, last] {
        if (last->joinable()) last->join();
        try { work(id, *run); } catch (...) { run->stop(); }
      });
    } catch (...) {
      thread_ = std::move(*last);  // no new thread to be had: the last one stays this object's to wait for
      return refuse(id, LockConsoleRefusal::helper);
    }
    run_ = std::move(run);
  }
  // Final: the service ends or loads other credentials.
  void stop() {
    std::thread thread;
    {
      std::lock_guard lock(mutex_);
      final_ = true;
      if (run_) run_->stop();
      thread = std::move(thread_);
    }
    if (thread.joinable()) thread.join();
  }

 private:
  struct Run {
    std::atomic<bool> stopped{false};
    std::mutex mutex;
    std::shared_ptr<LockConsoleHelper> helper;
    std::shared_ptr<LockConsoleChannel> channel;
    void stop() {
      stopped = true;
      std::shared_ptr<LockConsoleHelper> h; std::shared_ptr<LockConsoleChannel> c;
      { std::lock_guard lock(mutex); h = helper; c = channel; }
      if (c) c->abort();
      if (h) h->close();
    }
    template <class T> bool hold(std::shared_ptr<T>& place, const std::shared_ptr<T>& value) { std::lock_guard lock(mutex); if (stopped) return false; place = value; return true; }
  };
  static int64_t since(std::chrono::steady_clock::time_point from) { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - from).count(); }
  void refuse(const std::string& id, LockConsoleRefusal why) {
    recordHostEvent("hostAction", {{"action", lockConsoleAction}, {"stage", uint32_t(2)}, {"error", uint32_t(why)}, {"ok", false}});
    send_("{\"type\":\"host.lock-console.refused\",\"consoleId\":" + jsonQuote(id) + ",\"code\":" + jsonQuote(lockConsoleRefusalCode(why)) + '}');
  }
  void work(const std::string& id, Run& run) {
    const auto asked = std::chrono::steady_clock::now();
    if (run.stopped) return;
    const auto target = environment_.locked ? environment_.locked() : std::nullopt;
    if (!target) return refuse(id, LockConsoleRefusal::notLocked);
    if (environment_.needsSas && environment_.needsSas()) return refuse(id, LockConsoleRefusal::sas);
    const auto helper = environment_.launch ? environment_.launch(*target) : nullptr;
    if (!helper) return refuse(id, LockConsoleRefusal::helper);
    // From here the helper is ended on every way out.
    struct End { LockConsoleHelper& helper; ~End() { helper.close(); (void)helper.ended(); } } end{*helper};
    // Nothing of a Console that is over stays open until the next one.
    struct Leave { Run& run; ~Leave() { std::lock_guard lock(run.mutex); run.helper.reset(); run.channel.reset(); } } leave{run};
    if (!run.hold(run.helper, helper)) return;
    const auto channel = environment_.dial ? environment_.dial(id, run.stopped) : nullptr;
    if (!channel) { if (!run.stopped) refuse(id, LockConsoleRefusal::channel); return; }
    if (!run.hold(run.channel, channel)) { channel->abort(); return; }
    recordHostEvent("hostAction", {{"action", lockConsoleAction}, {"stage", uint32_t(1)}, {"readyMs", since(asked)}, {"ok", true}});
    const auto opened = std::chrono::steady_clock::now();
    std::mutex doneMutex; std::condition_variable done; bool closed = false;
    uint64_t sent = 0;
    std::thread up([&] {
      try {
        std::vector<uint8_t> bytes;
        while (helper->read(bytes)) {
          if (!channel->send(bytes.data(), bytes.size())) break;
          sent += bytes.size();
        }
        helper->close();
        channel->finish(lockConsoleReason(helper->ended()));
        std::unique_lock lock(doneMutex);
        if (!done.wait_for(lock, environment_.closing, [&] { return closed; })) { lock.unlock(); channel->abort(); }
      } catch (...) { helper->close(); channel->abort(); }  // out of memory: this Console ends, not the service
    });
    try {
      std::vector<uint8_t> bytes;
      bool taking = true;
      // After the helper's end this still waits for the other side to close.
      while (channel->receive(bytes)) if (taking && !helper->write(bytes.data(), bytes.size())) { taking = false; helper->close(); }
    } catch (...) { channel->abort(); }
    { std::lock_guard lock(doneMutex); closed = true; }
    done.notify_all();
    helper->close();
    up.join();
    const auto exit = lockconsole::exitOf(helper->ended());
    recordHostEvent("hostAction", {{"action", lockConsoleAction}, {"stage", uint32_t(3)}, {"error", lockConsoleEnd(exit)}, {"cause", exit.lifted ? uint32_t(1) : exit.covered ? uint32_t(2) : uint32_t(0)},
                                   {"kib", int64_t(sent / 1024)}, {"runSeconds", since(opened) / 1000}, {"ok", exit.end == lockconsole::End::unlocked}});
  }

  LockConsoleEnvironment environment_;
  Send send_;
  std::mutex mutex_;
  std::shared_ptr<Run> run_;
  std::thread thread_;
  bool final_ = false;
};
}  // namespace host
