#pragma once
// drive-v1 request multiplexer (docs/drive-redirection.md): WebDAV handlers
// submit file operations; each becomes one drive.request (or a binary kind-2
// write) with a strictly increasing id, at most 8 in flight (the relay's
// bound; more submitters wait), answered by the client's drive.response or
// binary kind-1 read data. A closed channel answers drive_unavailable.
//
// keep(true), drive-hold-v1: a lost channel keeps the calls. They wait, and
// resume() sends them again on the session's next channel with fresh ids. One
// that had been sent may have been done already; its second answer is read so:
//   * reads, writes (they name their offset), setsize, touch, flush and
//     deletable give the same result twice;
//   * deleting what is gone is done;
//   * "exists" for a new entry is done when it is what was asked for: a
//     folder, or a file that is still empty;
//   * a rename whose source is gone is done when the target is there.
// The last two ask the PC once more (a stat) before they answer.
// A look at an open folder (Call::look) is not kept: no program waits for it
// and the next look asks anew. While no channel is there it is refused at once.
#include "drive_dav.hpp"

namespace host::drive {
inline std::string requestJson(uint32_t id, const Call& call) {
  static const char* names[] = {"stat", "list", "read", "write", "create", "rename", "delete", "touch", "setsize", "flush", "deletable"};
  std::string out = "{\"type\":\"drive.request\",\"id\":" + std::to_string(id) + ",\"op\":\"" + names[int(call.op)] + "\",\"share\":" + jsonQuote(call.share) + ",\"path\":" + jsonQuote(call.path);
  switch (call.op) {
    case Op::stat: if (call.write) out += ",\"write\":true"; break;
    case Op::list: out += ",\"cursor\":" + std::to_string(call.cursor); break;
    case Op::read: out += ",\"offset\":" + std::to_string(call.offset) + ",\"length\":" + std::to_string(call.length); break;
    case Op::create: out += std::string(",\"dir\":") + (call.dir ? "true" : "false") + ",\"truncate\":" + (call.truncate ? "true" : "false") + detailsJson(call); break;
    case Op::rename: out += ",\"to\":" + jsonQuote(call.to) + ",\"replace\":" + (call.replace ? "true" : "false"); break;
    case Op::touch: out += detailsJson(call); break;
    case Op::setsize: out += ",\"size\":" + std::to_string(call.size); break;
    default: break;
  }
  return out + '}';
}
// [0x02][u32 id][u16 n][n bytes JSON header][data]
inline std::vector<uint8_t> writeFrame(uint32_t id, const Call& call) {
  const auto header = "{\"op\":\"write\",\"share\":" + jsonQuote(call.share) + ",\"path\":" + jsonQuote(call.path) + ",\"offset\":" + std::to_string(call.offset) + ",\"truncate\":" + (call.truncate ? "true" : "false") + '}';
  std::vector<uint8_t> out(7 + header.size() + call.data.size());
  out[0] = 2; for (int i = 0; i < 4; ++i) out[1 + i] = uint8_t(id >> (8 * i));
  out[5] = uint8_t(header.size()); out[6] = uint8_t(header.size() >> 8);
  std::copy(header.begin(), header.end(), out.begin() + 7);
  std::copy(call.data.begin(), call.data.end(), out.begin() + 7 + header.size());
  return out;
}
inline bool integerIn(const Json& value, double min, double max) { const auto* number = std::get_if<double>(&value.value); return number && std::isfinite(*number) && std::floor(*number) == *number && *number >= min && *number <= max; }
// An entry the client reported; false for anything outside the contract. `second`: revision 2 holds on its channel.
inline bool parseEntry(const Json& value, bool root, bool second, Entry& out) {
  const auto* fields = std::get_if<Json::Object>(&value.value); if (!fields) return false;
  for (const auto& [key, item] : *fields) { (void)item; if (key != "name" && key != "dir" && key != "size" && key != "modified" && key != "created" && key != "readOnly" && !(root && key == "space") && !(second && (key == "attributes" || key == "modifiedTicks" || key == "createdTicks"))) return false; }
  const auto* name = std::get_if<std::string>(&value.get("name").value); const auto* dir = std::get_if<bool>(&value.get("dir").value); const auto* readOnly = std::get_if<bool>(&value.get("readOnly").value);
  if (!name || !dir || !readOnly || !integerIn(value.get("size"), 0, 9007199254740991.0) || !integerIn(value.get("modified"), 0, 253402300799999.0) || !integerIn(value.get("created"), 0, 253402300799999.0)) return false;
  if (root ? !name->empty() : !safeName(*name)) return false;
  out.name = *name; out.dir = *dir; out.readOnly = *readOnly; out.size = uint64_t(value.get("size").number()); out.modified = int64_t(value.get("modified").number()); out.created = int64_t(value.get("created").number());
  if (out.dir && out.size) return false;
  if (fields->count("space")) {
    const auto& space = value.get("space"); const auto* parts = std::get_if<Json::Object>(&space.value);
    if (!parts || parts->size() != 2 || !integerIn(space.get("free"), 0, 9007199254740991.0) || !integerIn(space.get("total"), 0, 9007199254740991.0) || space.get("free").number() > space.get("total").number()) return false;
    out.hasSpace = true; out.free = uint64_t(space.get("free").number()); out.total = uint64_t(space.get("total").number());
  }
  if (fields->count("attributes")) {
    const int64_t marks = out.dir ? folderMarks : fileShown;
    if (!integerIn(value.get("attributes"), 0, double(marks))) return false;
    out.attributes = int64_t(value.get("attributes").number()); if (out.attributes & ~marks) return false;
  }
  for (const auto& [key, ticks] : {std::pair{"modifiedTicks", &out.modifiedTicks}, std::pair{"createdTicks", &out.createdTicks}})
    if (fields->count(key)) { if (!integerIn(value.get(key), 0, 9999)) return false; *ticks = int(value.get(key).number()); }
  return true;
}

class Requests final : public Backend {
 public:
  using SendText = std::function<bool(std::string)>;
  using SendBinary = std::function<bool(std::vector<uint8_t>)>;
  // A kept call older than this is answered as failed instead of sent again: its
  // program was told so by then (fs::Options::callTimeout), and a write must not land after that.
  static constexpr std::chrono::milliseconds resendLimit{60000};
  Requests(SendText text, SendBinary binary, std::chrono::milliseconds slotWait = std::chrono::seconds(65)) : text_(std::move(text)), binary_(std::move(binary)), slotWait_(slotWait) {}
  ~Requests() override { close(); }
  std::future<Result> submit(Call call) override {
    const auto asked = std::chrono::steady_clock::now();  // its program waits from here on, also for a free place
    std::unique_lock lock(mutex_);
    const auto refused = [&] { return closed_ || refusing_ || (parked_ && call.look); };
    if (!slots_.wait_for(lock, slotWait_, [&] { return refused() || pending_.size() < maxInFlight; })) return readyResult("drive_timeout");
    if (refused() || lastId_ == 0xffffffffu) return readyResult("drive_unavailable");
    Pending pending; pending.call = std::move(call); pending.since = asked;
    auto future = pending.promise.get_future();
    if (parked_) pending_.emplace(++lastId_, std::move(pending)); else dispatch(std::move(pending));
    return future;
  }
  // false: a message outside the contract (the caller ends the channel).
  bool receive(const Json& value) {
    const auto id = value.get("id");
    if (value.get("type").string() != "drive.response" || !integerIn(id, 1, 4294967295.0)) return false;
    std::lock_guard lock(mutex_);
    const auto found = pending_.find(uint32_t(id.number()));
    if (found == pending_.end()) return false;
    const auto& call = found->second.call; const Op op = found->second.question == Question::none ? call.op : Op::stat;
    Result result; const auto* ok = std::get_if<bool>(&value.get("ok").value);
    if (!ok) return false;
    if (!*ok) { result.error = value.get("error").string(); if (!errorCode(result.error)) return false; }
    else {
      if (op == Op::read) return false;
      // Of revision 2 a `touch` is answered like a `stat`: what the file has now, which need not be all that was asked for.
      if ((op == Op::stat || (op == Op::touch && revision_ >= 2)) && !parseEntry(value.get("entry"), call.path.empty(), revision_ >= 2, result.entry)) return false;
      if (op == Op::list) {
        const auto* entries = std::get_if<Json::Array>(&value.get("entries").value);
        if (!entries || entries->size() > 256) return false;
        for (const auto& item : *entries) { Entry entry; if (!parseEntry(item, false, revision_ >= 2, entry)) return false; result.entries.push_back(std::move(entry)); }
        if (std::holds_alternative<double>(value.get("next").value)) { if (!integerIn(value.get("next"), double(call.cursor) + 1, 4294967295.0)) return false; result.next = uint32_t(value.get("next").number()); }
      }
    }
    settle(found, std::move(result));
    return true;
  }
  bool receiveBinary(const std::vector<uint8_t>& data) {
    if (data.size() < 5 || data[0] != 1) return false;
    const uint32_t id = uint32_t(data[1]) | uint32_t(data[2]) << 8 | uint32_t(data[3]) << 16 | uint32_t(data[4]) << 24;
    std::lock_guard lock(mutex_);
    const auto found = pending_.find(id);
    if (found == pending_.end() || found->second.call.op != Op::read || data.size() - 5 > found->second.call.length) return false;
    Result result; result.data.assign(data.begin() + 5, data.end());
    settle(found, std::move(result));
    return true;
  }
  // For good: every call, waiting or later, is answered drive_unavailable.
  void close() { std::lock_guard lock(mutex_); closed_ = true; failAll(); }
  // The revision of the file operations that holds on this channel (drive.ready), and whether it takes `deletable` without revision 2.
  // A word of a later one would end the channel, so such a call is answered here instead, drive_unsupported, and nothing of it is sent.
  void revision(int value, bool deletable = false) { std::lock_guard lock(mutex_); revision_ = value; deletable_ = deletable; }
  // drive-hold-v1. Whether a call that cannot be sent waits for the next channel.
  void keep(bool value, std::chrono::milliseconds limit = resendLimit) { std::lock_guard lock(mutex_); keeps_ = value; limit_ = limit; }
  // The channel is lost: calls wait from here on.
  void park() {
    std::lock_guard lock(mutex_); if (closed_ || refusing_) return;
    parked_ = true;
    for (auto it = pending_.begin(); it != pending_.end();) {
      if (!it->second.call.look) { ++it; continue; }
      Result result; result.error = "drive_unavailable"; it->second.promise.set_value(std::move(result)); it = pending_.erase(it);
    }
    slots_.notify_all();
  }
  // The wait is over without a channel: what waits fails, and so does every call until resume().
  void refuse() { std::lock_guard lock(mutex_); if (closed_) return; refusing_ = true; parked_ = false; failAll(); }
  // The next channel takes requests: what waits is sent, in the order it was asked. How many had been sent before.
  size_t resume() {
    std::lock_guard lock(mutex_);
    if (closed_) return 0;
    parked_ = refusing_ = false;
    std::map<uint32_t, Pending> waiting; waiting.swap(pending_);
    const auto now = std::chrono::steady_clock::now(); size_t again = 0;
    for (auto& [id, pending] : waiting) {
      (void)id; pending.question = Question::none;
      if (now - pending.since >= limit_) { Result result; result.error = "drive_timeout"; pending.promise.set_value(std::move(result)); continue; }
      if (pending.sent) { pending.again = true; ++again; }
      if (parked_) pending_.emplace(++lastId_, std::move(pending)); else dispatch(std::move(pending));
    }
    slots_.notify_all();
    return again;
  }
  size_t inFlight() { std::lock_guard lock(mutex_); return pending_.size(); }
 private:
  // What a second answer left open: is the target there, is the source still there.
  enum class Question { none, target, source };
  struct Pending { Call call; std::promise<Result> promise; std::chrono::steady_clock::time_point since; bool sent = false, again = false; Question question = Question::none; std::string error; };
  SendText text_; SendBinary binary_; std::chrono::milliseconds slotWait_, limit_ = resendLimit;
  std::mutex mutex_; std::condition_variable slots_; bool closed_ = false, keeps_ = false, parked_ = false, refusing_ = false, deletable_ = false; int revision_ = 1; uint32_t lastId_ = 0; std::map<uint32_t, Pending> pending_;
  // Ids must reach the relay in order: assigned and queued under one lock (the caller's).
  void dispatch(Pending pending) {
    if (pending.call.second() && revision_ < 2 && !(deletable_ && pending.call.op == Op::deletable)) { Result result; result.error = "drive_unsupported"; pending.promise.set_value(std::move(result)); slots_.notify_all(); return; }
    const uint32_t id = ++lastId_; const auto& call = pending.call; bool sent;
    if (pending.question != Question::none) { Call stat; stat.op = Op::stat; stat.share = call.share; stat.path = pending.question == Question::target && call.op == Op::rename ? call.to : call.path; sent = text_(requestJson(id, stat)); }
    else sent = call.op == Op::write ? binary_(writeFrame(id, call)) : text_(requestJson(id, call));
    if (sent) pending.sent = true; else if (keeps_) parked_ = true;
    if (!sent && (!keeps_ || call.look)) { Result result; result.error = "drive_unavailable"; pending.promise.set_value(std::move(result)); slots_.notify_all(); return; }
    pending_.emplace(id, std::move(pending));
  }
  void settle(std::map<uint32_t, Pending>::iterator found, Result result) {
    Pending pending = std::move(found->second); pending_.erase(found);
    const auto op = pending.call.op;
    if (pending.question != Question::none) {
      const bool done = pending.question == Question::source ? result.error == "drive_not_found"
        : result.ok() && (op == Op::rename || (result.entry.dir == pending.call.dir && !result.entry.size));
      Result answer; if (!done) answer.error = pending.error;
      result = std::move(answer);
    } else if (pending.again && !result.ok()) {
      if (op == Op::remove && result.error == "drive_not_found") result.error.clear();
      else if (op == Op::create && result.error == "drive_exists") pending.question = Question::target;
      else if (op == Op::rename && result.error == "drive_not_found") pending.question = Question::target;
      else if (op == Op::rename && result.error == "drive_exists") pending.question = Question::source;
      if (pending.question != Question::none) { pending.error = result.error; dispatch(std::move(pending)); return; }
    }
    pending.promise.set_value(std::move(result)); slots_.notify_all();
  }
  void failAll() {
    for (auto& [id, pending] : pending_) { (void)id; Result result; result.error = "drive_unavailable"; pending.promise.set_value(std::move(result)); }
    pending_.clear(); slots_.notify_all();
  }
};
}
