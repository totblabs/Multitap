#pragma once
// file-drag-v1 on the Host: which files does this desktop drag right now? The PC asks when the pointer leaves its window with the
// button held (clipboard.grab). A drag of the mouse tells only the windows under the pointer what it carries, and an elevated
// process, as the worker is one, is never told by Explorer (UIPI). So a helper with the session user's own token puts a small,
// all but transparent window under the pointer (drag_files_native.hpp), reads the paths out of the drag, and says that it takes
// nothing. The window then stays under the pointer until the drag is over on this desktop, or is back in the picture
// (clipboard.grab.end): a button that is let go of outside the PC's window ends the drag over it, so nothing is moved or copied here.
//
//  * the frames between the service and the helper (Question, Answer),
//  * Files: the service's questions, answered on a thread of their own, never on the clipboard channel's.
#include "machine.hpp"
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace host::dragfiles {
inline constexpr char protocol[] = "file-drag-v1";
// How long the helper waits for a drag to come over its window (a drag under way is there with the next movement of the pointer), and
// the service for the helper's answer (a source may take a moment to name its files). A helper that has just been started gets longer.
inline constexpr uint32_t dragMs = 400, answerMs = 2000, firstAnswerMs = 5000;
inline constexpr size_t maxAnswerBytes = 8u << 20;

// files: the paths being dragged. none: no drag, or one of something else (text, or files that exist only inside a program or an
// archive). failed: the helper could not find out.
struct Answer {
  enum class Kind { files, none, failed } kind = Kind::failed;
  std::vector<std::string> paths;  // UTF-8
};

// ---- Frames: "g <n>\n" asks, "e\n" takes the window away; "<f|n|x> <n> <bytes>\n" and that many bytes (paths, each ended by a zero) answer.
inline std::string questionLine(uint32_t number) { return "g " + std::to_string(number) + "\n"; }
inline constexpr char endLine[] = "e\n";
inline char kindLetter(Answer::Kind kind) { return kind == Answer::Kind::files ? 'f' : kind == Answer::Kind::none ? 'n' : 'x'; }
inline std::string answerFrame(uint32_t number, const Answer& answer) {
  std::string payload;
  if (answer.kind == Answer::Kind::files) for (const auto& path : answer.paths) { payload += path; payload += '\0'; }
  if (payload.size() > maxAnswerBytes) return answerFrame(number, Answer{});
  return std::string(1, kindLetter(answer.kind)) + ' ' + std::to_string(number) + ' ' + std::to_string(payload.size()) + '\n' + payload;
}
inline std::optional<uint32_t> wholeNumber(const std::string& text, uint32_t most) {
  if (text.empty() || text.size() > 9 || text.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
  const auto value = std::stoul(text); if (value > most) return std::nullopt;
  return uint32_t(value);
}
// Takes one whole answer from the front of `bytes`. Nothing while it is not all there. Throws on anything the helper never writes.
inline std::optional<std::pair<uint32_t, Answer>> takeAnswer(std::string& bytes) {
  const auto line = bytes.find('\n');
  if (line == std::string::npos) { if (bytes.size() > 32) throw std::runtime_error("drag_files_frame"); return std::nullopt; }
  const auto second = bytes.find(' ', 2);
  if (line > 32 || line < 5 || bytes[1] != ' ' || second == std::string::npos || second >= line) throw std::runtime_error("drag_files_frame");
  const auto number = wholeNumber(bytes.substr(2, second - 2), 999999999), size = wholeNumber(bytes.substr(second + 1, line - second - 1), uint32_t(maxAnswerBytes));
  const char letter = bytes[0];
  if (!number || !size || (letter != 'f' && letter != 'n' && letter != 'x') || (letter == 'f') != (*size > 0)) throw std::runtime_error("drag_files_frame");
  if (bytes.size() < line + 1 + *size) return std::nullopt;
  Answer answer; answer.kind = letter == 'f' ? Answer::Kind::files : letter == 'n' ? Answer::Kind::none : Answer::Kind::failed;
  for (size_t at = line + 1, end = line + 1 + *size; at < end;) {
    const auto stop = bytes.find('\0', at);
    if (stop == std::string::npos || stop >= end || stop == at) throw std::runtime_error("drag_files_frame");
    answer.paths.push_back(bytes.substr(at, stop - at)); at = stop + 1;
  }
  bytes.erase(0, line + 1 + *size);
  return std::make_pair(*number, std::move(answer));
}

// ---- clipboard.grab.paths: what the service tells the worker, in pieces the worker's pipe takes (65,000 bytes a message) ------------
inline constexpr size_t pathsPageBytes = 30000;
inline std::vector<std::string> pathPages(const std::string& id, const Answer& answer, uint32_t milliseconds) {
  const auto head = [&](const char* result, bool more) {
    return "{\"type\":\"clipboard.grab.paths\",\"requestId\":" + jsonQuote(id) + ",\"result\":\"" + result + "\",\"ms\":" + std::to_string(milliseconds) + ",\"more\":" + (more ? "true" : "false") + ",\"paths\":["; };
  std::vector<std::string> pages;
  if (answer.kind == Answer::Kind::files) {
    std::vector<std::string> lists(1);
    for (const auto& path : answer.paths) {
      const auto quoted = jsonQuote(path);
      if (quoted.size() > 60000) return {head("failed", false) + "]}"};  // (one path no message holds)
      if (!lists.back().empty() && lists.back().size() + quoted.size() > pathsPageBytes) lists.emplace_back();
      if (!lists.back().empty()) lists.back() += ',';
      lists.back() += quoted;
    }
    for (size_t at = 0; at < lists.size(); ++at) pages.push_back(head("files", at + 1 < lists.size()) + lists[at] + "]}");
    return pages;
  }
  return {head(answer.kind == Answer::Kind::none ? "none" : "failed", false) + "]}"};
}

// ---- The service's side ------------------------------------------------------------------------------------------------------
// One running helper.
struct Channel {
  virtual ~Channel() = default;
  virtual bool say(const std::string& line) = 0;
  // The answer to question `number`; nothing when it did not come in time or the helper ended.
  virtual std::optional<Answer> answer(uint32_t number, uint32_t timeoutMs) = 0;
};
struct Access {
  // The signed-in, unlocked session of the stream, or nullopt.
  std::function<std::optional<DWORD>()> session;
  std::function<std::unique_ptr<Channel>(DWORD)> start;
};
// The questions of one stream, one after the other. prepare: the helper is there before the first question.
class Files {
 public:
  using Reply = std::function<void(const Answer&, uint32_t milliseconds)>;
  explicit Files(Access access) : access_(std::move(access)) {}
  ~Files() { stop(); }
  Files(const Files&) = delete;
  Files& operator=(const Files&) = delete;
  void prepare() { post({}); }
  // `reply` is called on this object's thread. A question that waited while a newer one came is not asked any more.
  void ask(Reply reply) { post({Item::Kind::ask, std::move(reply)}); }
  // The drag goes on on this desktop: the window under the pointer goes away.
  void end() { post({Item::Kind::end, {}}); }
  // The stream is over: the helper ends. Later calls do nothing until the next prepare().
  void close() { post({Item::Kind::close, {}}); }
  void stop() {
    { std::lock_guard lock(mutex_); stopping_ = true; }
    wake_.notify_all();
    if (thread_.joinable() && thread_.get_id() != std::this_thread::get_id()) thread_.join();
  }
 private:
  struct Item { enum class Kind { prepare, ask, end, close } kind = Kind::prepare; Reply reply; };
  void post(Item item) {
    std::lock_guard lock(mutex_);
    if (stopping_) return;
    if (!thread_.joinable()) { if (item.kind == Item::Kind::end || item.kind == Item::Kind::close) return; thread_ = std::thread([this] { run(); }); }
    // What waits is overtaken: a question by a newer one (which begins by taking the window away), everything by the end of the stream. So
    // the queue stays short, and no end is ever left out.
    using Kind = Item::Kind;
    std::erase_if(queue_, [&](const Item& waiting) { return item.kind == Kind::close || waiting.kind == item.kind || (item.kind == Kind::ask && waiting.kind == Kind::end); });
    queue_.push_back(std::move(item)); wake_.notify_one();
  }
  void run() {
    std::unique_lock lock(mutex_);
    for (;;) {
      wake_.wait(lock, [&] { return stopping_ || !queue_.empty(); });
      if (stopping_) break;
      auto item = std::move(queue_.front()); queue_.pop_front();
      lock.unlock();
      switch (item.kind) {
        case Item::Kind::prepare: (void)ready(); break;
        case Item::Kind::ask: question(item.reply); break;
        case Item::Kind::end: if (channel_) try { if (!channel_->say(endLine)) channel_.reset(); } catch (...) { channel_.reset(); } break;
        case Item::Kind::close: channel_.reset(); break;
      }
      lock.lock();
    }
    lock.unlock(); channel_.reset();
  }
  // The helper of the stream's session, started when there is none. False: nobody is signed in, or it does not start.
  bool ready() {
    std::optional<DWORD> session; try { session = access_.session(); } catch (...) {}
    if (!session) { channel_.reset(); return false; }
    if (channel_ && session_ == *session) return true;
    channel_.reset(); fresh_ = true; session_ = *session;
    try { channel_ = access_.start(*session); } catch (...) { channel_.reset(); }
    return channel_ != nullptr;
  }
  void question(const Reply& reply) {
    const auto began = GetTickCount64(); Answer answer;
    // A helper that has ended meanwhile (a sign-out, a crash) is replaced once.
    for (int attempt = 0; attempt < 2 && ready(); ++attempt) {
      const bool fresh = fresh_; fresh_ = false; std::optional<Answer> got;
      try { if (channel_->say(questionLine(++number_))) got = channel_->answer(number_, fresh ? firstAnswerMs : answerMs); } catch (...) { got.reset(); }
      if (got) { answer = std::move(*got); break; }
      channel_.reset(); if (fresh) break;
    }
    // What was read while the session locked or changed is not this session's.
    if (channel_) { std::optional<DWORD> again; try { again = access_.session(); } catch (...) {} if (!again || *again != session_) { channel_.reset(); answer = {}; } }
    try { reply(answer, uint32_t(std::min<uint64_t>(GetTickCount64() - began, 600000))); } catch (...) {}
  }
  Access access_; std::unique_ptr<Channel> channel_; DWORD session_ = 0; bool fresh_ = false; uint32_t number_ = 0;  // the thread's own
  std::mutex mutex_; std::condition_variable wake_; std::deque<Item> queue_; bool stopping_ = false; std::thread thread_;
};
}  // namespace host::dragfiles
