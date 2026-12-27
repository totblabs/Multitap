// WinFsp backend checks (docs/drive-redirection.md, "WinFsp backend"). Nothing is
// installed or mounted: the WinFsp exports are a fake table, the file-system
// callbacks are driven through the real FSP_FILE_SYSTEM_INTERFACE table against an
// in-memory PC (an NTFS-like drive-v1 client), the service<->helper wire/bridge/helper
// run over in-process pipes, the orchestrator uses a fake WinFsp mounter, and the
// installer logic uses a fake msiexec/registry.
#include "drive_redirection.hpp"
#include "drive_winfsp_helper.hpp"
#include "setup_winfsp.hpp"
#include <iostream>
#include <random>

using namespace host;
using namespace host::drive;

namespace {
int failures = 0, checks = 0;
#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; std::cerr << "FAIL line " << __LINE__ << ": " #condition "\n"; } } while (0)
#define CHECK_EQ(a, b) do { ++checks; const auto va = (a); const auto vb = (b); if (!(va == vb)) { ++failures; std::cerr << "FAIL line " << __LINE__ << ": " #a " == " #b " (" << va << " vs " << vb << ")\n"; } } while (0)
bool eventually(const std::function<bool()>& condition, int ms = 5000) { for (int i = 0; i < ms / 10; ++i) { if (condition()) return true; Sleep(10); } return condition(); }

// ---- the PC: an NTFS-like drive-v1 client with sparse files -------------------
std::string lowerKey(const std::string& path) { std::wstring w = wide(path); for (auto& c : w) c = wchar_t(towlower(c)); return utf8(w); }
class Mem final : public Backend {
 public:
  struct Node { std::string name; bool dir = false; uint64_t size = 0; std::map<uint64_t, std::array<uint8_t, 4096>> pages; int64_t modified = 1761300000000, created = 1761200000000;
    int64_t marks = -1; int modifiedTicks = 0, createdTicks = 0; bool locked() const { return !dir && marks >= 0 && (marks & FILE_ATTRIBUTE_READONLY); } };  // -1: an ordinary file, nothing is said
  std::mutex mutex; std::map<std::string, Node> nodes;  // lower-case path -> node ("" is the root)
  std::vector<Call> calls; std::map<std::string, std::string> fail;  // op name -> error code
  std::set<std::string> held; bool second = true;  // lower-case paths a program on the PC has open; false: an older app or server, revision 2 does not hold
  bool keeps = true;  // false: a store that keeps the times and marks it has, whatever it is asked (a phone's documents)
  bool folderTimes = false;  // as on NTFS: a folder's own time moves with every name that comes, goes or changes in it
  uint32_t page = 3; std::chrono::milliseconds delay{0}; std::atomic<int> inflight{0}, peak{0}, together{0}; std::atomic<bool> hold{false};
  std::atomic<size_t> reads{0}, readBytes{0}, flushes{0}; bool space = true; std::mutex threadsMutex_; std::vector<std::thread> threads_;
  Mem() { nodes[""] = Node{"", true}; }
  static std::string leaf(const std::string& p) { const auto s = p.rfind('/'); return s == std::string::npos ? p : p.substr(s + 1); }
  static std::string parent(const std::string& p) { const auto s = p.rfind('/'); return s == std::string::npos ? std::string() : p.substr(0, s); }
  void file(const std::string& path, const std::string& text) { std::lock_guard lock(mutex); Node n; n.name = leaf(path); n.size = text.size(); store(n, 0, reinterpret_cast<const uint8_t*>(text.data()), text.size()); if (!nodes.count(lowerKey(path))) bump(path); nodes[lowerKey(path)] = std::move(n); }
  void dir(const std::string& path) { std::lock_guard lock(mutex); Node n; n.name = leaf(path); n.dir = true; if (!nodes.count(lowerKey(path))) bump(path); nodes[lowerKey(path)] = n; }
  void gone(const std::string& path) { std::lock_guard lock(mutex); nodes.erase(lowerKey(path)); bump(path); }
  void renamed(const std::string& from, const std::string& to) { std::lock_guard lock(mutex); Node n = nodes[lowerKey(from)]; n.name = leaf(to); nodes.erase(lowerKey(from)); nodes[lowerKey(to)] = std::move(n); bump(from); bump(to); }
  void sparse(const std::string& path, uint64_t size) { std::lock_guard lock(mutex); Node n; n.name = leaf(path); n.size = size; nodes[lowerKey(path)] = std::move(n); }
  bool exists(const std::string& path) { std::lock_guard lock(mutex); return nodes.count(lowerKey(path)) != 0; }
  uint64_t sizeOf(const std::string& path) { std::lock_guard lock(mutex); return nodes[lowerKey(path)].size; }
  std::string content(const std::string& path) { std::lock_guard lock(mutex); const auto& n = nodes[lowerKey(path)]; std::string out(size_t(n.size), '\0'); load(n, 0, reinterpret_cast<uint8_t*>(out.data()), out.size()); return out; }
  std::string nameOf(const std::string& path) { std::lock_guard lock(mutex); return nodes[lowerKey(path)].name; }
  size_t count(Op op) { std::lock_guard lock(mutex); size_t n = 0; for (const auto& c : calls) n += c.op == op; return n; }
  std::future<Result> submit(Call call) override {
    if (!delay.count() && !hold) { std::promise<Result> p; p.set_value(run(call)); return p.get_future(); }
    // A promise-backed future (std::async's would block its caller on destruction, hiding the timeout paths under test).
    auto promise = std::make_shared<std::promise<Result>>(); auto future = promise->get_future();
    std::lock_guard lock(threadsMutex_);
    threads_.emplace_back([this, call, promise] {
      const int now = ++inflight; int seen = peak; while (now > seen && !peak.compare_exchange_weak(seen, now)) {}
      while (hold) std::this_thread::sleep_for(std::chrono::milliseconds(2));
      // [together] calls have to be on their way at once before any is answered (a busy machine starts the threads of one read late).
      for (int waited = 0; peak < together && waited < 5000; ++waited) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      std::this_thread::sleep_for(delay);
      auto r = run(call); --inflight; promise->set_value(std::move(r));
    });
    return future;
  }
  ~Mem() override { hold = false; std::lock_guard lock(threadsMutex_); for (auto& t : threads_) if (t.joinable()) t.join(); }
 private:
  void bump(const std::string& path) { if (folderTimes) if (const auto up = nodes.find(lowerKey(parent(path))); up != nodes.end()) up->second.modified += 1000; }
  static void store(Node& n, uint64_t offset, const uint8_t* data, size_t size) { for (size_t i = 0; i < size;) { const uint64_t at = offset + i, page = at / 4096; const size_t inPage = size_t(at % 4096), take = std::min<size_t>(4096 - inPage, size - i); auto& p = n.pages[page]; memcpy(p.data() + inPage, data + i, take); i += take; } }
  static void load(const Node& n, uint64_t offset, uint8_t* out, size_t size) { memset(out, 0, size); for (size_t i = 0; i < size;) { const uint64_t at = offset + i, page = at / 4096; const size_t inPage = size_t(at % 4096), take = std::min<size_t>(4096 - inPage, size - i); const auto found = n.pages.find(page); if (found != n.pages.end()) memcpy(out + i, found->second.data() + inPage, take); i += take; } }
  Entry entry(const Node& n) const {
    Entry e; e.name = n.name; e.dir = n.dir; e.size = n.dir ? 0 : n.size; e.modified = n.modified; e.created = n.created; e.readOnly = n.locked();
    if (second) { e.attributes = n.marks; e.modifiedTicks = n.modifiedTicks; e.createdTicks = n.createdTicks; } return e; }
  Result run(const Call& call) {
    std::lock_guard lock(mutex); if (call.second() && !second) { Result r; r.error = "drive_unsupported"; return r; }  // the service answers that itself (Requests): nothing reaches the PC
    calls.push_back(call);
    Result r; const auto err = [&](const char* code) { r.error = code; return r; };
    const auto f = fail.find(wire::opName(call.op)); if (f != fail.end()) { r.error = f->second; return r; }
    const std::string key = lowerKey(call.path); const auto found = nodes.find(key);
    switch (call.op) {
      case Op::stat: if (found == nodes.end()) { const auto up = nodes.find(lowerKey(parent(call.path))); return err(up != nodes.end() && !up->second.dir ? "drive_not_directory" : "drive_not_found"); }
        if (call.write && !found->second.dir) { if (held.count(key)) return err("drive_busy"); if (found->second.locked()) return err("drive_denied"); }
        r.entry = entry(found->second); if (key.empty() && space) { r.entry.hasSpace = true; r.entry.free = 5000000; r.entry.total = 9000000; } return r;
      case Op::list: {
        if (found == nodes.end()) return err("drive_not_found"); if (!found->second.dir) return err("drive_not_directory");
        std::vector<Entry> all; for (const auto& [k, n] : nodes) if (!k.empty() && parent(k) == key) all.push_back(entry(n));
        const size_t from = call.cursor, to = std::min(all.size(), from + page);
        for (size_t i = from; i < to; ++i) r.entries.push_back(all[i]);
        if (to < all.size()) r.next = uint32_t(to);
        return r; }
      case Op::read: {
        if (found == nodes.end()) return err("drive_not_found"); if (found->second.dir) return err("drive_is_directory");
        ++reads; const auto& n = found->second; if (call.offset >= n.size) return r;
        const size_t take = size_t(std::min<uint64_t>(call.length, n.size - call.offset)); r.data.resize(take); load(n, call.offset, r.data.data(), take); readBytes += take; return r; }
      case Op::write: {
        auto it = nodes.find(key);
        if (it == nodes.end()) return err("drive_not_found");
        if (it->second.dir) return err("drive_is_directory"); if (it->second.locked()) return err("drive_denied");
        if (call.truncate) { it->second.pages.clear(); it->second.size = 0; }
        store(it->second, call.offset, call.data.data(), call.data.size()); it->second.size = std::max<uint64_t>(it->second.size, call.offset + call.data.size()); it->second.modified += 1000; if (it->second.marks >= 0) it->second.marks |= FILE_ATTRIBUTE_ARCHIVE; return r; }
      case Op::create: {
        if (found != nodes.end()) return err("drive_exists");
        const auto p = nodes.find(lowerKey(parent(call.path))); if (p == nodes.end()) return err("drive_not_found"); if (!p->second.dir) return err("drive_not_directory");
        Node n; n.name = leaf(call.path); n.dir = call.dir; if (keeps) n.marks = call.attributes; nodes[key] = n; bump(call.path); return r; }
      case Op::rename: {
        if (found == nodes.end()) return err("drive_not_found");
        const std::string target = lowerKey(call.to); const auto dest = nodes.find(target);
        if (dest != nodes.end() && target != key) { if (!call.replace) return err("drive_exists"); if (dest->second.dir) return err("drive_is_directory"); if (dest->second.locked()) return err("drive_denied"); nodes.erase(dest); }
        const auto p = nodes.find(lowerKey(parent(call.to))); if (p == nodes.end()) return err("drive_not_found");
        std::map<std::string, Node> moved; Node self = found->second; self.name = leaf(call.to);
        for (auto it = nodes.begin(); it != nodes.end();) { if (it->first.rfind(key + "/", 0) == 0) { Node child = it->second; moved[target + it->first.substr(key.size())] = child; it = nodes.erase(it); } else ++it; }
        nodes.erase(key); nodes[target] = self; for (auto& [k, v] : moved) nodes[k] = v; bump(call.path); bump(call.to); return r; }
      case Op::remove: case Op::deletable: {
        if (found == nodes.end()) return err("drive_not_found"); if (held.count(key)) return err("drive_busy"); if (found->second.locked()) return err("drive_denied");
        if (found->second.dir) for (const auto& [k, n] : nodes) { (void)n; if (k.rfind(key + "/", 0) == 0) return err("drive_not_empty"); }
        if (call.op == Op::remove) { nodes.erase(found); bump(call.path); }
        return r; }
      case Op::touch: {
        if (found == nodes.end()) return err("drive_not_found"); auto& n = found->second; if (n.dir && (call.modified >= 0 || call.created >= 0)) return err("drive_is_directory");
        if (keeps && call.modified >= 0) { n.modified = call.modified; n.modifiedTicks = call.modifiedTicks; }
        if (keeps && call.created >= 0) { n.created = call.created; n.createdTicks = call.createdTicks; }
        if (keeps && call.attributes >= 0) { const int64_t given = n.dir ? folderGiven : fileMarks; n.marks = (std::max<int64_t>(n.marks, 0) & ~given) | (call.attributes & given); }
        if (second) r.entry = entry(n); return r; }
      case Op::setsize: {
        if (found == nodes.end()) return err("drive_not_found"); if (found->second.dir) return err("drive_is_directory"); if (found->second.locked()) return err("drive_denied");
        auto& n = found->second;
        if (call.size < n.size) { for (auto it = n.pages.begin(); it != n.pages.end();) { if (it->first * 4096 >= call.size) it = n.pages.erase(it); else ++it; } const auto last = n.pages.find(call.size / 4096); if (last != n.pages.end()) memset(last->second.data() + call.size % 4096, 0, 4096 - call.size % 4096); }
        n.size = call.size; return r; }
      case Op::flush: if (found == nodes.end()) return err("drive_not_found"); ++flushes; return r;
    }
    return err("drive_io_failed");
  }
};

// ---- a fake WinFsp ---------------------------------------------------------------
struct DirBuf { std::vector<std::vector<uint8_t>> entries; };
struct FakeFsp {
  std::mutex mutex; std::vector<std::string> events; FSP_FSCTL_VOLUME_PARAMS params{}; std::wstring device; const FSP_FILE_SYSTEM_INTERFACE* table = nullptr; FSP_FILE_SYSTEM* fs = nullptr;
  NTSTATUS createStatus = 0, startStatus = 0, mountStatus = 0; wchar_t letter = L'Z'; wchar_t mountPoint[3]{}; int created = 0, deleted = 0;
  std::function<void()> beforeMount;
  static FakeFsp*& current() { static FakeFsp* value = nullptr; return value; }
  fs::Api api() {
    current() = this; fs::Api a;
    a.create = [](PWSTR d, const FSP_FSCTL_VOLUME_PARAMS* p, const FSP_FILE_SYSTEM_INTERFACE* t, FSP_FILE_SYSTEM** out) -> NTSTATUS {
      auto& s = *current(); std::lock_guard lock(s.mutex); if (s.createStatus) return s.createStatus; s.events.push_back("create"); s.device = d; s.params = *p; s.table = t; ++s.created;
      s.fs = static_cast<FSP_FILE_SYSTEM*>(calloc(1, sizeof(FSP_FILE_SYSTEM))); *out = s.fs; return 0; };
    a.destroy = [](FSP_FILE_SYSTEM* f) { auto& s = *current(); std::lock_guard lock(s.mutex); s.events.push_back("delete"); ++s.deleted; free(f); if (s.fs == f) s.fs = nullptr; };
    a.setMountPoint = [](FSP_FILE_SYSTEM* f, PWSTR m) -> NTSTATUS { auto& s = *current(); if (s.beforeMount) s.beforeMount(); std::lock_guard lock(s.mutex); if (s.mountStatus) return s.mountStatus; s.events.push_back(std::string("mount:") + (m[0] == L'*' ? "auto" : "fixed")); s.mountPoint[0] = s.letter; s.mountPoint[1] = L':'; f->MountPoint = s.mountPoint; return 0; };
    a.removeMountPoint = [](FSP_FILE_SYSTEM*) { auto& s = *current(); std::lock_guard lock(s.mutex); s.events.push_back("unmount"); };
    a.startDispatcher = [](FSP_FILE_SYSTEM*, ULONG n) -> NTSTATUS { auto& s = *current(); std::lock_guard lock(s.mutex); if (s.startStatus) return s.startStatus; s.events.push_back("start:" + std::to_string(n)); return 0; };
    a.stopDispatcher = [](FSP_FILE_SYSTEM*) { auto& s = *current(); std::lock_guard lock(s.mutex); s.events.push_back("stop"); };
    a.acquireDirectoryBuffer = [](PVOID* b, BOOLEAN reset, PNTSTATUS st) -> BOOLEAN { *st = 0; if (!*b) { *b = new DirBuf; return TRUE; } if (reset) { static_cast<DirBuf*>(*b)->entries.clear(); return TRUE; } return FALSE; };
    a.fillDirectoryBuffer = [](PVOID* b, FSP_FSCTL_DIR_INFO* info, PNTSTATUS) -> BOOLEAN { static_cast<DirBuf*>(*b)->entries.emplace_back(reinterpret_cast<uint8_t*>(info), reinterpret_cast<uint8_t*>(info) + info->Size); return TRUE; };
    a.releaseDirectoryBuffer = [](PVOID*) {};
    a.readDirectoryBuffer = [](PVOID* b, PWSTR marker, PVOID buffer, ULONG length, PULONG done) {
      auto& list = static_cast<DirBuf*>(*b)->entries;
      const auto name = [](const std::vector<uint8_t>& e) { const auto* i = reinterpret_cast<const FSP_FSCTL_DIR_INFO*>(e.data()); std::wstring n(reinterpret_cast<const wchar_t*>(i->FileNameBuf), (i->Size - sizeof(FSP_FSCTL_DIR_INFO)) / 2); return n; };
      std::sort(list.begin(), list.end(), [&](const auto& x, const auto& y) { return _wcsicmp(name(x).c_str(), name(y).c_str()) < 0; });
      ULONG used = 0; for (const auto& e : list) { if (marker && _wcsicmp(name(e).c_str(), marker) <= 0) continue; const ULONG size = (ULONG(e.size()) + 7) & ~7u; if (used + size > length) break; memset(static_cast<uint8_t*>(buffer) + used, 0, size); memcpy(static_cast<uint8_t*>(buffer) + used, e.data(), e.size()); used += size; }
      *done = used; };
    a.deleteDirectoryBuffer = [](PVOID* b) { delete static_cast<DirBuf*>(*b); *b = nullptr; };
    a.version = [](PUINT32 v) -> NTSTATUS { *v = 0x00020001; return 0; };
    return a;
  }
  std::vector<std::string> log() { std::lock_guard lock(mutex); return events; }
  // The notices, as the real ones take them: records of 8 bytes' steps between Begin and End, by the whole name on the volume.
  struct Told { std::wstring name; DWORD action, filter; int part; };
  std::vector<Told> told; size_t said = 0; int begins = 0, ends = 0, parts = 0; bool open = false, misused = false; NTSTATUS beginStatus = 0, endStatus = 0;
  static void notifies(fs::Api& a) {
    a.notifyBegin = [](FSP_FILE_SYSTEM* f, ULONG timeout) -> NTSTATUS { auto& s = *current(); std::lock_guard lock(s.mutex); if (s.beginStatus) return s.beginStatus; s.misused = s.misused || s.open || f != s.fs || timeout; s.open = true; ++s.begins; return 0; };
    a.notify = [](FSP_FILE_SYSTEM* f, FSP_FSCTL_NOTIFY_INFO* info, SIZE_T size) -> NTSTATUS {
      auto& s = *current(); std::lock_guard lock(s.mutex); s.misused = s.misused || !s.open || f != s.fs || !size || size > 65535; ++s.parts;
      for (size_t at = 0; at < size;) {
        const auto* one = reinterpret_cast<const FSP_FSCTL_NOTIFY_INFO*>(reinterpret_cast<const uint8_t*>(info) + at); const size_t step = (one->Size + 7) & ~size_t(7);
        if (one->Size <= sizeof(FSP_FSCTL_NOTIFY_INFO) || at + step > size || one->FileNameBuf[0] != L'\\') { s.misused = true; break; }
        s.told.push_back({std::wstring(one->FileNameBuf, (one->Size - sizeof(FSP_FSCTL_NOTIFY_INFO)) / sizeof(WCHAR)), one->Action, one->Filter, s.parts}); at += step;
      }
      return 0; };
    a.notifyEnd = [](FSP_FILE_SYSTEM* f) -> NTSTATUS { auto& s = *current(); std::lock_guard lock(s.mutex); s.misused = s.misused || !s.open || f != s.fs; if (s.endStatus) return s.endStatus; s.open = false; ++s.ends; return 0; };
  }
  // What was told since the last time: + came, - went, * changed; of a file or a folder (f, d), its marks, size or time (a, s, t).
  std::string heard() {
    std::lock_guard lock(mutex); std::string out;
    for (; said < told.size(); ++said) {
      const auto& one = told[said]; out += one.action == FILE_ACTION_ADDED ? '+' : one.action == FILE_ACTION_REMOVED ? '-' : one.action == FILE_ACTION_MODIFIED ? '*' : '?';
      for (const auto& [bit, sign] : {std::pair{FILE_NOTIFY_CHANGE_FILE_NAME, 'f'}, std::pair{FILE_NOTIFY_CHANGE_DIR_NAME, 'd'}, std::pair{FILE_NOTIFY_CHANGE_ATTRIBUTES, 'a'}, std::pair{FILE_NOTIFY_CHANGE_SIZE, 's'}, std::pair{FILE_NOTIFY_CHANGE_LAST_WRITE, 't'}}) if (one.filter & DWORD(bit)) out += sign;
      out += ' ' + utf8(one.name) + ';';
    }
    return out;
  }
};
// Calls through the interface table WinFsp would use.
struct Vol {
  FSP_FILE_SYSTEM* fs; const FSP_FILE_SYSTEM_INTERFACE* t;
  explicit Vol(FakeFsp& f) : fs(f.fs), t(f.table) {}
  std::wstring name;  // the last Open or Create answered: the name Windows is told ("" none)
  UINT32 access = 0;  // what open() asks for
  template <class F> NTSTATUS answered(F&& run, FSP_FSCTL_FILE_INFO* i) {
    std::wstring text(FSP_FSCTL_TRANSACT_PATH_SIZEMAX / sizeof(WCHAR), L'\0'); FSP_FSCTL_OPEN_FILE_INFO all{}; all.NormalizedName = text.data(); all.NormalizedNameSize = FSP_FSCTL_TRANSACT_PATH_SIZEMAX;
    const NTSTATUS status = run(&all.FileInfo); *i = all.FileInfo; text.resize(all.NormalizedNameSize == FSP_FSCTL_TRANSACT_PATH_SIZEMAX ? 0 : all.NormalizedNameSize / sizeof(WCHAR)); name = text; return status;
  }
  NTSTATUS open(const wchar_t* n, PVOID* c, FSP_FSCTL_FILE_INFO* i) { return answered([&](FSP_FSCTL_FILE_INFO* info) { return t->Open(fs, const_cast<PWSTR>(n), 0, access, c, info); }, i); }
  NTSTATUS create(const wchar_t* n, bool dir, PVOID* c, FSP_FSCTL_FILE_INFO* i) { return answered([&](FSP_FSCTL_FILE_INFO* info) { return t->Create(fs, const_cast<PWSTR>(n), dir ? FILE_DIRECTORY_FILE : FILE_NON_DIRECTORY_FILE, 0, 0, nullptr, 0, c, info); }, i); }
  NTSTATUS sec(const wchar_t* n, UINT32* attr) { std::vector<uint8_t> sd(512); SIZE_T size = sd.size(); return t->GetSecurityByName(fs, const_cast<PWSTR>(n), attr, sd.data(), &size); }
  NTSTATUS read(PVOID c, std::string& out, UINT64 off, ULONG len) { out.assign(len, '\0'); ULONG done = 0; const NTSTATUS s = t->Read(fs, c, out.data(), off, len, &done); out.resize(done); return s; }
  NTSTATUS write(PVOID c, const std::string& data, UINT64 off, FSP_FSCTL_FILE_INFO* i, bool end = false, bool constrained = false, ULONG* done = nullptr) { ULONG d = 0; std::string copy = data; const NTSTATUS s = t->Write(fs, c, copy.data(), off, ULONG(copy.size()), end, constrained, &d, i); if (done) *done = d; return s; }
  void cleanup(PVOID c, const wchar_t* n, ULONG flags) { t->Cleanup(fs, c, const_cast<PWSTR>(n), flags); }
  void close(PVOID c) { t->Close(fs, c); }
  std::vector<std::wstring> list(PVOID c, bool* ok = nullptr, ULONG capacity = 1 << 16) {
    std::vector<std::wstring> names; std::vector<uint8_t> buffer(capacity); std::wstring marker; bool first = true;
    for (int rounds = 0; rounds < 200; ++rounds) {
      ULONG used = 0; const NTSTATUS s = t->ReadDirectory(fs, c, nullptr, first ? nullptr : marker.data(), buffer.data(), ULONG(buffer.size()), &used); first = false;
      if (s) { if (ok) *ok = false; return names; }
      if (!used) break;
      for (ULONG at = 0; at < used;) { const auto* info = reinterpret_cast<const FSP_FSCTL_DIR_INFO*>(buffer.data() + at); if (!info->Size) break; names.emplace_back(reinterpret_cast<const wchar_t*>(info->FileNameBuf), (info->Size - sizeof(FSP_FSCTL_DIR_INFO)) / 2); marker = names.back(); at += (info->Size + 7) & ~7u; }
    }
    if (ok) *ok = true; return names;
  }
};
std::wstring currentSid() { return fs::currentUserSid(); }
fs::Options options(const std::string& id = "docs", bool readOnly = false) {
  fs::Options o; o.shareId = id; o.token = std::string(sharePrefix) + randomToken(); o.label = L"Documents (PC)"; o.readOnly = readOnly; o.ownerSid = currentSid(); o.callTimeout = std::chrono::milliseconds(3000); o.dispatcherThreads = 4; return o;
}

// ---- pure rules ------------------------------------------------------------------
void rules() {
  CHECK(fs::toDrivePath(L"\\") == std::optional<std::string>(""));
  CHECK(fs::toDrivePath(L"\\a") == std::optional<std::string>("a"));
  CHECK(fs::toDrivePath(L"\\a\\b\\c.txt") == std::optional<std::string>("a/b/c.txt"));
  CHECK(fs::toDrivePath(L"\\a\\b\\") == std::optional<std::string>("a/b"));
  CHECK(fs::toDrivePath(L"\\\uD55C\uAE00 \uD3F4\uB354\\\uD30C\uC77C.txt") == std::optional<std::string>(utf8(L"\uD55C\uAE00 \uD3F4\uB354/\uD30C\uC77C.txt")));
  CHECK(fs::toDrivePath(L"\\\U0001F600\\x") == std::optional<std::string>(utf8(L"\U0001F600/x")));
  for (const wchar_t* bad : {L"a\\b", L"", L"\\a:stream", L"\\a\\b:$DATA", L"\\CON", L"\\a\\nul.txt", L"\\a.", L"\\a ", L"\\a\\..", L"\\a\\.", L"\\a?b", L"\\a*", L"\\a|b", L"\\a<b", L"\\a\"b"})
    CHECK(!fs::toDrivePath(bad));
  CHECK(!fs::toDrivePath(nullptr));
  CHECK(!fs::toDrivePath((L"\\" + std::wstring(256, L'x')).c_str()));   // component above 255
  CHECK(fs::toDrivePath((L"\\" + std::wstring(255, L'x')).c_str()));
  std::wstring deep; for (int i = 0; i < 64; ++i) deep += L"\\d"; CHECK(fs::toDrivePath(deep.c_str()));
  deep += L"\\d"; CHECK(!fs::toDrivePath(deep.c_str()));            // 65 levels
  std::wstring longPath; while (longPath.size() < 1030) longPath += L"\\" + std::wstring(100, L'y'); CHECK(!fs::toDrivePath(longPath.c_str()));
  // Long paths below the drive-v1 bound work (6 levels, > 300 characters).
  std::wstring ok; for (int i = 0; i < 6; ++i) ok += L"\\" + std::wstring(60, wchar_t(L'a' + i)); CHECK(ok.size() > 300 && fs::toDrivePath(ok.c_str()));
  CHECK_EQ(fs::statusFor("drive_not_found"), STATUS_OBJECT_NAME_NOT_FOUND);
  CHECK_EQ(fs::statusFor("drive_not_found", true), STATUS_FILE_INVALID);
  CHECK_EQ(fs::statusFor("drive_exists"), STATUS_OBJECT_NAME_COLLISION);
  CHECK_EQ(fs::statusFor("drive_not_empty"), STATUS_DIRECTORY_NOT_EMPTY);
  CHECK_EQ(fs::statusFor("drive_read_only"), STATUS_MEDIA_WRITE_PROTECTED);
  CHECK_EQ(fs::statusFor("drive_denied"), STATUS_ACCESS_DENIED);
  CHECK_EQ(fs::statusFor("drive_link_refused"), STATUS_ACCESS_DENIED);
  CHECK_EQ(fs::statusFor("drive_unavailable"), STATUS_NETWORK_NAME_DELETED);
  CHECK_EQ(fs::statusFor("drive_share_unknown"), STATUS_NETWORK_NAME_DELETED);
  CHECK_EQ(fs::statusFor("drive_busy"), STATUS_SHARING_VIOLATION);
  CHECK_EQ(fs::statusFor("drive_no_space"), STATUS_DISK_FULL);
  CHECK_EQ(fs::statusFor("drive_is_directory"), STATUS_FILE_IS_A_DIRECTORY);
  CHECK_EQ(fs::statusFor("drive_not_directory"), STATUS_NOT_A_DIRECTORY);
  CHECK_EQ(fs::statusFor("drive_timeout"), STATUS_IO_TIMEOUT);
  CHECK_EQ(fs::statusFor("drive_io_failed"), STATUS_UNEXPECTED_IO_ERROR);
  CHECK_EQ(fs::statusFor("something_else"), STATUS_UNEXPECTED_IO_ERROR);
  CHECK_EQ(fs::statusFor(""), STATUS_SUCCESS);
  CHECK_EQ(fs::toUnixMs(fs::toFileTime(1761300000123)), 1761300000123);
  CHECK_EQ(fs::toUnixMs(0), 0); CHECK_EQ(fs::allocationFor(0), 0u); CHECK_EQ(fs::allocationFor(1), 4096u); CHECK_EQ(fs::allocationFor(4096), 4096u); CHECK_EQ(fs::allocationFor(4097), 8192u);
  CHECK(fs::indexNumber("a/b") != fs::indexNumber("a/c") && fs::indexNumber("") != 0);
}

// ---- the wire ---------------------------------------------------------------------
void wireChecks() {
  using namespace wire;
  std::vector<Call> calls;
  { Call c; c.op = Op::stat; c.share = "a1"; c.path = ""; calls.push_back(c); }
  { Call c; c.op = Op::stat; c.share = "a1"; c.path = "n"; c.write = true; calls.push_back(c); }
  { Call c; c.op = Op::list; c.share = "a1"; c.path = "d"; c.cursor = 7; calls.push_back(c); c.look = true; calls.push_back(c); c.op = Op::stat; c.path = ""; c.cursor = 0; calls.push_back(c); }
  { Call c; c.op = Op::read; c.share = "a1"; c.path = "f/g.bin"; c.offset = 5368709120ULL; c.length = 262144; calls.push_back(c); }
  { Call c; c.op = Op::write; c.share = "a1"; c.path = "f"; c.offset = 4294967296ULL; c.truncate = false; c.data = {1, 2, 3}; calls.push_back(c); }
  { Call c; c.op = Op::write; c.share = "a1"; c.path = "f"; c.truncate = true; c.data = {9}; calls.push_back(c); }
  { Call c; c.op = Op::create; c.share = "a1"; c.path = "n"; c.dir = true; calls.push_back(c); }
  { Call c; c.op = Op::rename; c.share = "a1"; c.path = "n"; c.to = "m"; c.replace = true; calls.push_back(c); }
  { Call c; c.op = Op::remove; c.share = "a1"; c.path = "n"; calls.push_back(c); }
  { Call c; c.op = Op::touch; c.share = "a1"; c.path = "n"; c.modified = 1761300000000; calls.push_back(c); }
  { Call c; c.op = Op::touch; c.share = "a1"; c.path = "n"; c.modified = 1761300000000; c.modifiedTicks = 4567; c.created = 0; c.createdTicks = 9999; c.attributes = 0x27; calls.push_back(c); }
  { Call c; c.op = Op::touch; c.share = "a1"; c.path = "n"; c.created = 7; calls.push_back(c); c.created = -1; c.attributes = 0; calls.push_back(c); }
  { Call c; c.op = Op::create; c.share = "a1"; c.path = "n"; c.attributes = 0x26; calls.push_back(c); c.dir = true; c.attributes = 0x02; calls.push_back(c); }
  { Call c; c.op = Op::setsize; c.share = "a1"; c.path = "n"; c.size = 9007199254740991ULL; calls.push_back(c); }
  { Call c; c.op = Op::flush; c.share = "a1"; c.path = "n"; calls.push_back(c); }
  { Call c; c.op = Op::deletable; c.share = "a1"; c.path = "n"; calls.push_back(c); }
  uint32_t id = 1;
  for (const auto& call : calls) {
    const auto bytes = encode(callFrame(id, call)); wire::Frame frame; size_t at = 0;
    CHECK(readFrame([&](uint8_t* b, size_t n) { const size_t take = std::min(n, bytes.size() - at); memcpy(b, bytes.data() + at, take); at += take; return take; }, frame));
    Call parsed; CHECK(callParse(frame, parsed));
    CHECK(parsed.op == call.op && parsed.share == call.share && parsed.path == call.path && parsed.to == call.to && parsed.offset == call.offset && parsed.length == call.length && parsed.cursor == call.cursor && parsed.dir == call.dir && parsed.truncate == call.truncate && parsed.replace == call.replace && parsed.modified == call.modified && parsed.size == call.size && parsed.data == call.data);
    CHECK(parsed.created == call.created && parsed.modifiedTicks == call.modifiedTicks && parsed.createdTicks == call.createdTicks && parsed.attributes == call.attributes && parsed.write == call.write && parsed.look == call.look && parsed.second() == call.second());
    CHECK_EQ(frame.id, id); ++id;
  }
  // The service never trusts the helper beyond drive-v1.
  const auto reject = [](const std::string& header, const std::vector<uint8_t>& data = {}, uint32_t frameId = 5) { wire::Frame f; f.kind = Kind::call; f.id = frameId; f.header = header; f.data = data; Call c; return !callParse(f, c); };
  CHECK(reject("{\"op\":\"format\",\"share\":\"a\",\"path\":\"\"}"));
  CHECK(reject("{\"op\":\"stat\",\"share\":\"bad id\",\"path\":\"\"}"));
  CHECK(reject("{\"op\":\"stat\",\"share\":\"a\",\"path\":\"../x\"}"));
  CHECK(reject("{\"op\":\"stat\",\"share\":\"a\",\"path\":\"a:b\"}"));
  CHECK(reject("{\"op\":\"stat\",\"share\":\"a\",\"path\":\"\"}", {1}));                         // data only on write
  CHECK(reject("{\"op\":\"stat\",\"share\":\"a\",\"path\":\"\"}", {}, 0));                       // id 0 is control
  for (const char* rest : {"\"\",\"write\":true", "\"f\",\"write\":false", "\"f\",\"write\":1", "\"f\",\"write\":\"true\"", "\"f\",\"write\":null"}) CHECK(reject("{\"op\":\"stat\",\"share\":\"a\",\"path\":" + std::string(rest) + "}"));
  for (const char* bad : {"\"stat\",\"look\":false", "\"list\",\"cursor\":0,\"look\":1", "\"flush\",\"look\":true", "\"read\",\"offset\":0,\"length\":1,\"look\":true"}) CHECK(reject("{\"share\":\"a\",\"path\":\"f\",\"op\":" + std::string(bad) + "}"));
  CHECK(reject("{\"op\":\"read\",\"share\":\"a\",\"path\":\"f\",\"offset\":0,\"length\":262145}"));
  CHECK(reject("{\"op\":\"read\",\"share\":\"a\",\"path\":\"f\",\"offset\":0,\"length\":0}"));
  CHECK(reject("{\"op\":\"read\",\"share\":\"a\",\"path\":\"f\",\"offset\":-1,\"length\":1}"));
  CHECK(reject("{\"op\":\"read\",\"share\":\"a\",\"path\":\"f\",\"offset\":9007199254740992,\"length\":1}"));
  CHECK(reject("{\"op\":\"write\",\"share\":\"a\",\"path\":\"f\",\"offset\":0,\"truncate\":false}"));         // empty data
  CHECK(reject("{\"op\":\"write\",\"share\":\"a\",\"path\":\"f\",\"offset\":5,\"truncate\":true}", {1}));    // truncate only at 0
  CHECK(reject("{\"op\":\"write\",\"share\":\"a\",\"path\":\"\",\"offset\":0,\"truncate\":true}", {1}));      // root
  CHECK(reject("{\"op\":\"write\",\"share\":\"a\",\"path\":\"f\",\"offset\":0,\"truncate\":false}", std::vector<uint8_t>(262145, 1)));
  CHECK(reject("{\"op\":\"create\",\"share\":\"a\",\"path\":\"f\",\"dir\":true,\"truncate\":true}"));
  CHECK(reject("{\"op\":\"create\",\"share\":\"a\",\"path\":\"\",\"dir\":false,\"truncate\":false}"));
  CHECK(reject("{\"op\":\"rename\",\"share\":\"a\",\"path\":\"f\",\"to\":\"f\",\"replace\":false}"));
  CHECK(reject("{\"op\":\"rename\",\"share\":\"a\",\"path\":\"f\",\"to\":\"\",\"replace\":false}"));
  CHECK(reject("{\"op\":\"delete\",\"share\":\"a\",\"path\":\"\"}"));
  CHECK(reject("{\"op\":\"deletable\",\"share\":\"a\",\"path\":\"\"}"));
  CHECK(reject("{\"op\":\"touch\",\"share\":\"a\",\"path\":\"f\",\"modified\":-1}"));
  for (const char* rest : {"", ",\"modifiedTicks\":1", ",\"created\":5,\"modifiedTicks\":1", ",\"modified\":5,\"modifiedTicks\":10000", ",\"modified\":5,\"modifiedTicks\":-1", ",\"created\":-1", ",\"attributes\":16", ",\"attributes\":128", ",\"attributes\":4096", ",\"attributes\":4198432", ",\"attributes\":-1", ",\"attributes\":\"2\""})
    CHECK(reject("{\"op\":\"touch\",\"share\":\"a\",\"path\":\"f\"" + std::string(rest) + "}"));
  for (const char* rest : {"true,\"truncate\":false,\"attributes\":4", "true,\"truncate\":false,\"attributes\":32", "false,\"truncate\":false,\"attributes\":16", "false,\"truncate\":false,\"modified\":5", "false,\"truncate\":false,\"created\":5"})
    CHECK(reject("{\"op\":\"create\",\"share\":\"a\",\"path\":\"f\",\"dir\":" + std::string(rest) + "}"));
  CHECK(reject("{\"op\":\"setsize\",\"share\":\"a\",\"path\":\"\",\"size\":1}"));
  CHECK(reject("{\"op\":\"setsize\",\"share\":\"a\",\"path\":\"f\",\"size\":9007199254740992}"));
  CHECK(reject("{\"op\":\"setsize\",\"share\":\"a\",\"path\":\"f\"}"));
  CHECK(reject("{not json"));
  // Results.
  Result r; r.entry.name = "x"; r.entry.size = 5368709120ULL; r.entry.modified = 5; r.entry.created = 4; r.entries.push_back(r.entry); Entry root; root.dir = true; root.hasSpace = true; root.free = 1; root.total = 2; r.entries.push_back(root); r.next = 9; r.data = {7, 8};
  wire::Frame rf = resultFrame(77, r); Result back; CHECK(resultParse(rf, back));
  CHECK(back.ok() && back.entry.name == "x" && back.entry.size == 5368709120ULL && back.entries.size() == 2 && back.entries[1].hasSpace && back.entries[1].total == 2 && back.next == std::optional<uint32_t>(9) && back.data == r.data);
  // Marks and the steps below a ms, with and without a volume's space; an entry that has none of it is written as it always was.
  { Entry e; e.name = "m"; e.modified = 5; e.created = 4; CHECK(entryJson(e) == "[\"m\",false,0,5,4,false]"); e.hasSpace = true; e.free = 1; e.total = 2; CHECK(entryJson(e) == "[\"m\",false,0,5,4,false,true,1,2]");
    for (const bool space : {false, true}) for (const auto& [marks, first, second] : {std::tuple{int64_t(0x26), 1, 9999}, std::tuple{int64_t(0x401021), 0, 0}, std::tuple{int64_t(0), 0, 0}, std::tuple{int64_t(-1), 0, 3}}) {
      e.hasSpace = space; e.attributes = marks; e.modifiedTicks = first; e.createdTicks = second; Entry seen; CHECK(entryParse(JsonParser::parse(entryJson(e)), seen));
      CHECK(seen.attributes == marks && seen.modifiedTicks == first && seen.createdTicks == second && seen.hasSpace == space && seen.name == "m" && seen.modified == 5); }
    for (const char* bad : {"-2,0,0", "16,0,0", "262176,0,0", "2,10000,0", "2,0,-1", "2,0"}) { Entry seen; CHECK(!entryParse(JsonParser::parse("[\"m\",false,0,5,4,false,false,0,0," + std::string(bad) + "]"), seen)); } }
  Result bad; bad.error = "drive_not_found"; Result badBack; CHECK(resultParse(resultFrame(1, bad), badBack) && badBack.error == "drive_not_found");
  wire::Frame broken; broken.kind = Kind::result; broken.header = "{\"ok\":true,\"entry\":[1,2]}"; Result unused; CHECK(!resultParse(broken, unused));
  // Frames: truncated / oversize / unknown kind end the stream.
  { const auto good = encode(controlFrame("{\"type\":\"stop\"}")); size_t at = 0; wire::Frame f; CHECK(!readFrame([&](uint8_t* b, size_t n) { const size_t take = std::min(n, good.size() - 3 - at); memcpy(b, good.data() + at, take); at += take; return take; }, f)); }
  { std::vector<uint8_t> huge{0xff, 0xff, 0xff, 0x7f}; size_t at = 0; wire::Frame f; CHECK(!readFrame([&](uint8_t* b, size_t n) { const size_t take = std::min(n, huge.size() - at); memcpy(b, huge.data() + at, take); at += take; return take; }, f)); }
  { auto odd = encode(controlFrame("{}")); odd[4] = 9; size_t at = 0; wire::Frame f; CHECK(!readFrame([&](uint8_t* b, size_t n) { const size_t take = std::min(n, odd.size() - at); memcpy(b, odd.data() + at, take); at += take; return take; }, f)); }
}

// ---- the file system -----------------------------------------------------------------
void mountAndSecurity() {
  Mem mem; FakeFsp fsp; const auto api = fsp.api();
  {
    auto o = options(); const auto token = o.token; fs::ShareFs share(api, mem, o);
    std::wstring letter; CHECK_EQ(share.mount(letter), 0); CHECK(letter == L"Z");
    const auto log = fsp.log();
    CHECK(log.size() == 3 && log[0] == "create" && log[1] == "start:4" && log[2] == "mount:auto");            // dispatcher before the mount point
    CHECK(fsp.device == L"WinFsp.Net");                                                                         // a network volume: no recycle bin, no indexing
    CHECK(fsp.params.Prefix == std::wstring(L"\\multitap\\") + wide(token) && std::wstring(fsp.params.FileSystemName) == L"Multitap");
    CHECK(fsp.params.FlushAndPurgeOnCleanup && fsp.params.PersistentAcls && fsp.params.CasePreservedNames && !fsp.params.CaseSensitiveSearch && fsp.params.UnicodeOnDisk && !fsp.params.ReparsePoints && !fsp.params.NamedStreams && !fsp.params.ExtendedAttributes && !fsp.params.ReadOnlyVolume);
    CHECK_EQ(fsp.params.MaxComponentLength, 255); CHECK_EQ(fsp.params.FileInfoTimeout, 1000u); CHECK(fsp.params.IrpTimeout >= 90000 && fsp.params.SectorSize == 4096);
    CHECK(share.mount(letter) == STATUS_INVALID_PARAMETER);                                                     // once
    // The drive belongs to this logon session only: the process is not a service, so WinFsp uses DefineDosDevice itself.
    Vol v(fsp);
    FSP_FSCTL_VOLUME_INFO info{}; CHECK_EQ(v.t->GetVolumeInfo(fsp.fs, &info), 0);
    CHECK(info.TotalSize == 9000000 && info.FreeSize == 5000000 && std::wstring(info.VolumeLabel, info.VolumeLabelLength / 2) == L"Documents (PC)");
    mem.space = false; share.setReadOnly(false); FSP_FSCTL_VOLUME_INFO unknown{}; CHECK_EQ(v.t->GetVolumeInfo(fsp.fs, &unknown), 0); CHECK(unknown.FreeSize > (1ULL << 39));   // unknown space does not look full
    share.unmount();
    const auto after = fsp.log();
    CHECK(after.size() == 6 && after[3] == "unmount" && after[4] == "stop" && after[5] == "delete");           // drive first, then the dispatcher, then the volume
    share.unmount(); CHECK_EQ(fsp.deleted, 1);
  }
  // Failures leave nothing behind.
  { FakeFsp bad; bad.createStatus = STATUS_ACCESS_DENIED; Mem m; fs::ShareFs s(bad.api(), m, options()); std::wstring l; CHECK_EQ(s.mount(l), STATUS_ACCESS_DENIED); CHECK(l.empty() && bad.created == 0); }
  { FakeFsp bad; bad.startStatus = STATUS_INSUFFICIENT_RESOURCES; Mem m; fs::ShareFs s(bad.api(), m, options()); std::wstring l; CHECK_EQ(s.mount(l), STATUS_INSUFFICIENT_RESOURCES); CHECK_EQ(bad.deleted, 1); }
  { FakeFsp bad; bad.mountStatus = STATUS_NO_SUCH_DEVICE; Mem m; fs::ShareFs s(bad.api(), m, options()); std::wstring l; CHECK_EQ(s.mount(l), STATUS_NO_SUCH_DEVICE); const auto log = bad.log(); CHECK(log.size() >= 4 && log[log.size() - 2] == "stop" && log.back() == "delete"); }
  { fs::Api incomplete; Mem m; fs::ShareFs s(incomplete, m, options()); std::wstring l; CHECK_EQ(s.mount(l), STATUS_NOT_SUPPORTED); }
  { auto o = options(); o.ownerSid.clear(); Mem m; FakeFsp f; fs::ShareFs s(f.api(), m, o); std::wstring l; CHECK(!s.hasSecurity() && s.mount(l) == STATUS_NOT_SUPPORTED); }   // fail closed without an owner
}

void securityDescriptor() {
  Mem mem; FakeFsp fsp; const auto api = fsp.api(); fs::ShareFs share(api, mem, options()); std::wstring l; CHECK_EQ(share.mount(l), 0);
  mem.file("a.txt", "hi"); Vol v(fsp);
  std::vector<uint8_t> sd(1024); SIZE_T size = 4; UINT32 attr = 0;
  CHECK_EQ(v.t->GetSecurityByName(fsp.fs, const_cast<PWSTR>(L"\\a.txt"), &attr, sd.data(), &size), STATUS_BUFFER_OVERFLOW); CHECK(size > 20 && size < 1024);
  size = sd.size(); CHECK_EQ(v.t->GetSecurityByName(fsp.fs, const_cast<PWSTR>(L"\\a.txt"), &attr, sd.data(), &size), 0);
  CHECK(IsValidSecurityDescriptor(sd.data()));
  CHECK(attr == (FILE_ATTRIBUTE_ARCHIVE));
  BOOL present = FALSE, defaulted = FALSE; PACL acl = nullptr; CHECK(GetSecurityDescriptorDacl(sd.data(), &present, &acl, &defaulted) && present && acl);
  SECURITY_DESCRIPTOR_CONTROL control = 0; DWORD revision = 0; GetSecurityDescriptorControl(sd.data(), &control, &revision); CHECK((control & SE_DACL_PROTECTED) != 0);
  std::set<std::wstring> sids; for (DWORD i = 0; i < acl->AceCount; ++i) { void* ace = nullptr; GetAce(acl, i, &ace); auto* a = static_cast<ACCESS_ALLOWED_ACE*>(ace); CHECK_EQ(a->Header.AceType, ACCESS_ALLOWED_ACE_TYPE); LPWSTR text = nullptr; ConvertSidToStringSidW(reinterpret_cast<PSID>(&a->SidStart), &text); sids.insert(text); LocalFree(text); }
  CHECK(sids == (std::set<std::wstring>{currentSid(), L"S-1-5-18", L"S-1-5-32-544"}));      // owner, SYSTEM, Administrators: nobody else, not Everyone
  PSID owner = nullptr; BOOL ownerDefaulted = FALSE; GetSecurityDescriptorOwner(sd.data(), &owner, &ownerDefaulted); LPWSTR ownerText = nullptr; ConvertSidToStringSidW(owner, &ownerText); CHECK(std::wstring(ownerText) == currentSid()); LocalFree(ownerText);
  // GetSecurity / SetSecurity: the same descriptor; changes are accepted and not stored.
  PVOID ctx = nullptr; FSP_FSCTL_FILE_INFO info{}; CHECK_EQ(v.open(L"\\a.txt", &ctx, &info), 0);
  size = sd.size(); CHECK_EQ(v.t->GetSecurity(fsp.fs, ctx, sd.data(), &size), 0); CHECK_EQ(v.t->SetSecurity(fsp.fs, ctx, DACL_SECURITY_INFORMATION, sd.data()), 0);
  v.close(ctx); share.unmount();
}

void basicFlow() {
  Mem mem; FakeFsp fsp; const auto api = fsp.api(); fs::ShareFs share(api, mem, options()); std::wstring l; CHECK_EQ(share.mount(l), 0); Vol v(fsp);
  mem.dir("docs"); mem.file("docs/readme.txt", "hello world");
  UINT32 attr = 0; CHECK_EQ(v.sec(L"\\", &attr), 0); CHECK(attr == FILE_ATTRIBUTE_DIRECTORY);
  CHECK_EQ(v.sec(L"\\docs\\readme.txt", &attr), 0); CHECK(attr == FILE_ATTRIBUTE_ARCHIVE);
  CHECK_EQ(v.sec(L"\\docs\\README.TXT", &attr), 0);                                         // case-insensitive
  CHECK_EQ(v.sec(L"\\nothing", &attr), STATUS_OBJECT_NAME_NOT_FOUND);
  CHECK_EQ(v.sec(L"\\a:stream", &attr), STATUS_OBJECT_NAME_INVALID);
  CHECK_EQ(v.sec(L"\\docs\\readme.txt\\x", &attr), STATUS_OBJECT_PATH_NOT_FOUND);              // a file used as a folder
  PVOID ctx = nullptr; FSP_FSCTL_FILE_INFO info{};
  CHECK_EQ(v.open(L"\\docs\\readme.txt", &ctx, &info), 0);
  CHECK(info.FileSize == 11 && info.AllocationSize == 4096 && (info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 && info.LastWriteTime == fs::toFileTime(1761300000000) && info.CreationTime == fs::toFileTime(1761200000000) && info.IndexNumber != 0);
  std::string text; CHECK_EQ(v.read(ctx, text, 0, 100), 0); CHECK(text == "hello world");
  CHECK_EQ(v.read(ctx, text, 6, 5), 0); CHECK(text == "world");
  CHECK_EQ(v.read(ctx, text, 11, 5), STATUS_END_OF_FILE); CHECK_EQ(v.read(ctx, text, 1000, 5), STATUS_END_OF_FILE);
  CHECK_EQ(v.read(ctx, text, 0, 0), 0);
  FSP_FSCTL_FILE_INFO again{}; CHECK_EQ(v.t->GetFileInfo(fsp.fs, ctx, &again), 0); CHECK(again.FileSize == 11);
  v.cleanup(ctx, L"\\docs\\readme.txt", 0); v.close(ctx);
  // A directory handle refuses file I/O, a file refuses directory listing.
  CHECK_EQ(v.open(L"\\docs", &ctx, &info), 0); CHECK(info.FileAttributes == FILE_ATTRIBUTE_DIRECTORY && info.FileSize == 0); CHECK_EQ(v.read(ctx, text, 0, 4), STATUS_FILE_IS_A_DIRECTORY); v.close(ctx);
  CHECK_EQ(v.open(L"\\docs\\readme.txt", &ctx, &info), 0); ULONG used = 0; std::vector<uint8_t> buffer(512); CHECK_EQ(v.t->ReadDirectory(fsp.fs, ctx, nullptr, nullptr, buffer.data(), 512, &used), STATUS_NOT_A_DIRECTORY); v.close(ctx);
  CHECK_EQ(v.open(L"\\missing.txt", &ctx, &info), STATUS_OBJECT_NAME_NOT_FOUND);
  // Create + write + close.
  CHECK_EQ(v.create(L"\\docs\\new.txt", false, &ctx, &info), 0); CHECK(mem.exists("docs/new.txt") && info.FileSize == 0);
  FSP_FSCTL_FILE_INFO winfo{}; CHECK_EQ(v.write(ctx, "abcdef", 0, &winfo), 0); CHECK_EQ(winfo.FileSize, 6u);
  CHECK_EQ(v.write(ctx, "XY", 2, &winfo), 0); CHECK(mem.content("docs/new.txt") == "abXYef" && winfo.FileSize == 6);
  ULONG done = 0; CHECK_EQ(v.write(ctx, "++", 0, &winfo, true, false, &done), 0); CHECK(mem.content("docs/new.txt") == "abXYef++" && done == 2);           // write to end
  CHECK_EQ(v.write(ctx, "zzzzzz", 6, &winfo, false, true, &done), 0); CHECK(done == 2 && mem.content("docs/new.txt") == "abXYefzz");                    // constrained: not past the end
  CHECK_EQ(v.write(ctx, "q", 100, &winfo, false, true, &done), 0); CHECK(done == 0);
  CHECK_EQ(mem.flushes.load(), 0u);
  v.cleanup(ctx, L"\\docs\\new.txt", 0); CHECK_EQ(mem.flushes.load(), 0u);                  // whole on the PC already; its disk is waited for only when a program asks
  v.close(ctx);
  CHECK_EQ(v.create(L"\\docs\\new.txt", false, &ctx, &info), STATUS_OBJECT_NAME_COLLISION);
  CHECK_EQ(v.create(L"\\nodir\\x.txt", false, &ctx, &info), STATUS_OBJECT_PATH_NOT_FOUND);
  CHECK_EQ(v.create(L"\\docs\\sub", true, &ctx, &info), 0); CHECK((info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 && mem.exists("docs/sub")); v.close(ctx);
  // Explicit Flush.
  CHECK_EQ(v.open(L"\\docs\\new.txt", &ctx, &info), 0); CHECK_EQ(v.write(ctx, "1", 0, &winfo), 0);
  FSP_FSCTL_FILE_INFO finfo{}; CHECK_EQ(v.t->Flush(fsp.fs, ctx, &finfo), 0); CHECK_EQ(mem.flushes.load(), 1u); CHECK_EQ(v.t->Flush(fsp.fs, nullptr, &finfo), 0); v.cleanup(ctx, L"\\docs\\new.txt", 0); CHECK_EQ(mem.flushes.load(), 1u);
  v.close(ctx);
  // The last write time reaches the PC; the times of the last access and the last change nobody keeps there.
  CHECK_EQ(v.open(L"\\docs\\new.txt", &ctx, &info), 0);
  CHECK_EQ(v.t->SetBasicInfo(fsp.fs, ctx, INVALID_FILE_ATTRIBUTES, 0, 6, fs::toFileTime(1700000000000), 8, &info), 0); CHECK(mem.nodes[lowerKey("docs/new.txt")].modified == 1700000000000);
  const size_t touched = mem.count(Op::touch); CHECK_EQ(v.t->SetBasicInfo(fsp.fs, ctx, INVALID_FILE_ATTRIBUTES, 0, 6, 0, 8, &info), 0); CHECK(mem.nodes[lowerKey("docs/new.txt")].modified == 1700000000000 && mem.count(Op::touch) == touched);
  v.close(ctx);
  share.unmount();
}

// Marks and times go both ways as they are on the PC, and what a program sets beside the contents is one question to it.
void marksAndTimes() {
  const UINT32 archive = FILE_ATTRIBUTE_ARCHIVE, hidden = FILE_ATTRIBUTE_HIDDEN, system = FILE_ATTRIBUTE_SYSTEM, readOnly = FILE_ATTRIBUTE_READONLY, folder = FILE_ATTRIBUTE_DIRECTORY, normal = FILE_ATTRIBUTE_NORMAL, leave = INVALID_FILE_ATTRIBUTES;
  const UINT32 writes = FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES | FILE_WRITE_DATA | FILE_APPEND_DATA, sets = FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES;
  Mem mem; FakeFsp fsp; const auto api = fsp.api(); auto o = options(); o.fileInfoTimeoutMs = 60000;  // nothing changes on the PC by itself here: what is known stays known, also on a slow machine
  fs::ShareFs share(api, mem, o); std::wstring l; CHECK_EQ(share.mount(l), 0); Vol v(fsp); FSP_FSCTL_FILE_INFO info{};
  const auto node = [&](const std::string& path) { std::lock_guard lock(mem.mutex); return mem.nodes[lowerKey(path)]; };
  const auto asked = [&](Op op) { std::lock_guard lock(mem.mutex); std::vector<Call> out; for (const auto& c : mem.calls) if (c.op == op) out.push_back(c); return out; };
  const auto changes = [&] { std::lock_guard lock(mem.mutex); return std::count_if(mem.calls.begin(), mem.calls.end(), [](const Call& c) { return c.op != Op::stat && c.op != Op::list && c.op != Op::read; }); };
  const auto open = [&](const std::wstring& path, UINT32 access) { PVOID c = nullptr; CHECK_EQ(v.answered([&](FSP_FSCTL_FILE_INFO* i) { return v.t->Open(fsp.fs, const_cast<PWSTR>(path.c_str()), 0, access, &c, i); }, &info), 0); return c; };
  const auto make = [&](const std::wstring& path, UINT32 access, UINT32 marks, bool dir = false) { PVOID c = nullptr; CHECK_EQ(v.answered([&](FSP_FSCTL_FILE_INFO* i) { return v.t->Create(fsp.fs, const_cast<PWSTR>(path.c_str()), dir ? FILE_DIRECTORY_FILE : FILE_NON_DIRECTORY_FILE, access, marks, nullptr, 0, &c, i); }, &info), 0); return c; };
  const auto done = [&](PVOID c, const std::wstring& path) { v.cleanup(c, path.c_str(), 0); v.close(c); };
  const auto set = [&](PVOID c, UINT32 marks, UINT64 created, UINT64 written) { return v.t->SetBasicInfo(fsp.fs, c, marks, created, 0, written, 0, &info); };
  // What a folder's window reads of one name, and what a lookup says of it. Both must agree.
  const auto shown = [&](const std::wstring& name) {
    PVOID c = open(L"\\", sets); std::vector<uint8_t> buffer(1 << 16); ULONG used = 0; FSP_FSCTL_FILE_INFO out{}; CHECK_EQ(v.t->ReadDirectory(fsp.fs, c, nullptr, nullptr, buffer.data(), ULONG(buffer.size()), &used), 0); done(c, L"\\");
    for (ULONG at = 0; at < used;) { const auto* row = reinterpret_cast<const FSP_FSCTL_DIR_INFO*>(buffer.data() + at); if (std::wstring(reinterpret_cast<const wchar_t*>(row->FileNameBuf), (row->Size - sizeof(FSP_FSCTL_DIR_INFO)) / 2) == name) out = row->FileInfo; at += (row->Size + 7) & ~7u; }
    UINT32 looked = 0; CHECK_EQ(v.sec((L"\\" + name).c_str(), &looked), 0); CHECK_EQ(out.FileAttributes, looked); return out; };
  constexpr UINT64 written = 133445556667778889ULL, created = 133333333333333331ULL;  // times of the PC's own disk, to 100 ns
  {
    // As they are on the PC: Word's owner file and the recycle bin are hidden, a file without any mark has none.
    std::lock_guard lock(mem.mutex);
    const auto put = [&](const std::string& name, bool dir, int64_t marks) { Mem::Node n; n.name = name; n.dir = dir; n.marks = marks; n.modified = fs::toUnixMs(written); n.modifiedTicks = 8889; n.created = fs::toUnixMs(created); n.createdTicks = 3331; mem.nodes[lowerKey(name)] = n; };
    put("~$report.docx", false, hidden | archive); put("$RECYCLE.BIN", true, hidden | system); put("thumbs.db", false, hidden | system | archive); put("bare.txt", false, 0); put("plain.txt", false, -1); put("locked.txt", false, readOnly | archive); put("pics", true, -1);
  }
  for (const auto& [name, marks] : std::map<std::wstring, UINT32>{{L"~$report.docx", hidden | archive}, {L"$RECYCLE.BIN", folder | hidden | system}, {L"thumbs.db", hidden | system | archive}, {L"bare.txt", normal}, {L"plain.txt", archive}, {L"locked.txt", readOnly | archive}, {L"pics", folder}}) {
    const auto row = shown(name); CHECK_EQ(row.FileAttributes, marks); CHECK_EQ(row.LastWriteTime, written); CHECK_EQ(row.CreationTime, created);
    PVOID c = open(L"\\" + name, sets); CHECK_EQ(info.FileAttributes, marks); CHECK_EQ(info.LastWriteTime, written); CHECK_EQ(info.CreationTime, created); done(c, L"\\" + name);
  }
  // A file whose contents are only online says so, and Explorer does not read it for a picture of it. Nothing here does either: no
  // listing, lookup or opening asks for a byte, and a program that reads gets the block it asked for, without any read ahead.
  const UINT32 online = FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
  { std::lock_guard lock(mem.mutex); Mem::Node n; n.name = "cloud.jpg"; n.size = 3 << 20; n.marks = online | archive; mem.nodes["cloud.jpg"] = n; }
  share.setReadOnly(false); const size_t fetched = mem.reads; CHECK_EQ(shown(L"cloud.jpg").FileAttributes, online | archive); PVOID a = open(L"\\cloud.jpg", sets | FILE_READ_DATA); CHECK_EQ(info.FileAttributes, online | archive);
  CHECK_EQ(v.t->GetFileInfo(fsp.fs, a, &info), 0); CHECK_EQ(info.FileAttributes, online | archive); CHECK_EQ(set(a, online | hidden | archive, 0, 0), 0); CHECK_EQ(asked(Op::touch).back().attributes, int64_t(hidden | archive));
  CHECK_EQ(info.FileAttributes, online | hidden | archive); CHECK_EQ(shown(L"cloud.jpg").FileAttributes, online | hidden | archive); CHECK_EQ(mem.reads.load(), fetched);
  { std::string text; CHECK_EQ(v.read(a, text, 0, 65536), 0); CHECK_EQ(text.size(), 65536u); } CHECK_EQ(mem.reads.load(), fetched + 1); done(a, L"\\cloud.jpg"); { std::lock_guard lock(mem.mutex); mem.calls.clear(); }
  // Made with marks: they go along with the creation. An ordinary file or folder says nothing, and neither do marks nobody keeps.
  a = make(L"\\~$new.docx", writes, hidden | FILE_ATTRIBUTE_TEMPORARY); CHECK_EQ(info.FileAttributes, hidden | archive); CHECK_EQ(v.write(a, "me", 0, &info), 0); done(a, L"\\~$new.docx");
  CHECK_EQ(node("~$new.docx").marks, int64_t(hidden | archive)); CHECK_EQ(shown(L"~$new.docx").FileAttributes, hidden | archive);
  a = make(L"\\private", sets, hidden | system, true); CHECK_EQ(info.FileAttributes, folder | hidden); done(a, L"\\private"); CHECK_EQ(node("private").marks, int64_t(hidden));
  for (const UINT32 marks : {normal, archive, UINT32(FILE_ATTRIBUTE_TEMPORARY), 0u}) { const auto path = L"\\o" + std::to_wstring(marks); a = make(path, writes, marks); CHECK_EQ(info.FileAttributes, archive); done(a, path); CHECK_EQ(asked(Op::create).back().attributes, -1); }
  a = make(L"\\ordinary", sets, 0, true); done(a, L"\\ordinary"); CHECK_EQ(asked(Op::create).back().attributes, -1); CHECK_EQ(asked(Op::touch).size(), 0u);
  // A file copied to the share gets both its times to 100 ns and its marks in one question, and the next listing says the same: a
  // second robocopy finds nothing to do.
  a = make(L"\\copy.jpg", writes, archive); CHECK_EQ(v.write(a, "jpeg", 0, &info), 0); auto before = changes();
  CHECK_EQ(set(a, hidden | archive, created, written), 0); CHECK(info.FileAttributes == (hidden | archive) && info.LastWriteTime == written && info.CreationTime == created && info.FileSize == 4); CHECK_EQ(changes(), before + 1);
  done(a, L"\\copy.jpg"); CHECK_EQ(changes(), before + 1); { const auto row = shown(L"copy.jpg"); CHECK_EQ(row.LastWriteTime, written); CHECK_EQ(row.CreationTime, created); CHECK_EQ(row.FileAttributes, hidden | archive); }
  { const auto call = asked(Op::touch).back(); CHECK(call.modified == fs::toUnixMs(written) && call.modifiedTicks == 8889 && call.created == fs::toUnixMs(created) && call.createdTicks == 3331 && call.attributes == int64_t(hidden | archive)); }
  // Each of them alone; what a program leaves alone is not sent, and neither are marks that are so already.
  a = open(L"\\copy.jpg", sets); CHECK_EQ(set(a, leave, 0, written + 1), 0); { const auto call = asked(Op::touch).back(); CHECK(call.modifiedTicks == 8890 && call.created == -1 && call.attributes == -1); }
  CHECK_EQ(set(a, leave, created + 1, 0), 0); { const auto call = asked(Op::touch).back(); CHECK(call.modified == -1 && call.createdTicks == 3332 && call.attributes == -1); }
  CHECK_EQ(set(a, archive, 0, 0), 0); { const auto call = asked(Op::touch).back(); CHECK(call.modified == -1 && call.created == -1 && call.attributes == int64_t(archive)); } CHECK_EQ(info.FileAttributes, archive);
  before = changes(); CHECK_EQ(set(a, archive, 0, 0), 0); CHECK_EQ(set(a, leave, ~0ULL, ~0ULL - 1), 0); CHECK_EQ(set(a, leave, 0, 0), 0); CHECK_EQ(changes(), before);
  CHECK_EQ(set(a, normal, 0, 0), 0); CHECK_EQ(info.FileAttributes, normal); CHECK_EQ(node("copy.jpg").marks, 0); done(a, L"\\copy.jpg"); CHECK_EQ(shown(L"copy.jpg").FileAttributes, normal);
  // A read-only file: Windows itself refuses to write to it or to delete it by the mark it is shown. Clearing the mark (attrib -r,
  // Explorer's question) reaches the PC, and then it goes.
  a = open(L"\\locked.txt", sets); CHECK_EQ(set(a, archive, 0, 0), 0); CHECK_EQ(info.FileAttributes, archive); done(a, L"\\locked.txt"); CHECK(!node("locked.txt").locked()); CHECK_EQ(shown(L"locked.txt").FileAttributes, archive);
  a = open(L"\\locked.txt", DELETE); CHECK_EQ(v.t->SetDelete(fsp.fs, a, const_cast<PWSTR>(L"\\locked.txt"), TRUE), 0); v.cleanup(a, L"\\locked.txt", FspCleanupDelete); v.close(a); CHECK(!mem.exists("locked.txt"));
  // Copied read-only: the mark is given with the creation, the contents come afterwards. As on a local disk both work: the PC gets the
  // mark when the last program that can write to the file here has closed it. Until then it is shown.
  for (const bool late : {false, true}) {
    const std::wstring path = late ? L"\\later.pdf" : L"\\sealed.pdf"; const std::string name = late ? "later.pdf" : "sealed.pdf"; const std::string bytes(300000, 'p');
    a = make(path, writes, late ? archive : readOnly | archive); if (late) { CHECK_EQ(v.write(a, bytes, 0, &info), 0); CHECK_EQ(set(a, readOnly | archive, 0, written), 0); }
    CHECK_EQ(info.FileAttributes, readOnly | archive); CHECK(!node(name).locked()); PVOID b = open(path, writes), r = open(path, sets); CHECK_EQ(info.FileAttributes, readOnly | archive);
    CHECK_EQ(v.write(a, bytes, 0, &info), 0); CHECK_EQ(info.FileAttributes, readOnly | archive); v.cleanup(a, path.c_str(), 0); CHECK(!node(name).locked());
    CHECK_EQ(v.write(b, "!", bytes.size(), &info), 0); before = changes(); v.cleanup(b, path.c_str(), 0); CHECK_EQ(changes(), before + 1); CHECK(node(name).locked() && mem.content(name) == bytes + "!");
    done(r, path); v.close(a); v.close(b); CHECK_EQ(changes(), before + 1); CHECK_EQ(shown(path.substr(1)).FileAttributes, readOnly | archive);
  }
  // Taken back before that: nothing is left to do at the end.
  a = make(L"\\twice.txt", writes, readOnly); CHECK_EQ(set(a, archive, 0, 0), 0); CHECK_EQ(info.FileAttributes, archive); before = changes(); done(a, L"\\twice.txt"); CHECK_EQ(changes(), before); CHECK(!node("twice.txt").locked());
  // Written anew: the marks a program names come to those the file has; superseded, they take their place.
  const auto anew = [&](UINT32 marks, BOOLEAN replace) { PVOID c = open(L"\\copy.jpg", writes); before = changes(); CHECK_EQ(v.t->Overwrite(fsp.fs, c, marks, replace, 0, &info), 0); done(c, L"\\copy.jpg"); return changes() - before; };
  CHECK_EQ(anew(archive, FALSE), 1); CHECK_EQ(anew(hidden | archive, FALSE), 2); CHECK_EQ(shown(L"copy.jpg").FileAttributes, hidden | archive); CHECK_EQ(anew(archive, FALSE), 1); CHECK_EQ(shown(L"copy.jpg").FileAttributes, hidden | archive);
  CHECK_EQ(anew(normal, TRUE), 2); CHECK_EQ(shown(L"copy.jpg").FileAttributes, archive); CHECK_EQ(anew(readOnly | archive, FALSE), 2); CHECK(node("copy.jpg").locked() && mem.sizeOf("copy.jpg") == 0);
  // Of a folder HIDDEN alone is given, and its times stay the PC's.
  a = open(L"\\pics", sets); before = changes(); CHECK_EQ(set(a, folder | hidden | system | readOnly, created + 5, written + 5), 0); CHECK_EQ(changes(), before + 1); { const auto call = asked(Op::touch).back(); CHECK(call.attributes == int64_t(hidden) && call.modified == -1 && call.created == -1); }
  CHECK_EQ(info.FileAttributes, folder | hidden); CHECK_EQ(info.LastWriteTime, written); before = changes(); CHECK_EQ(set(a, folder | hidden | system, 0, written + 5), 0); CHECK_EQ(changes(), before); CHECK_EQ(set(a, folder, 0, 0), 0); CHECK_EQ(info.FileAttributes, folder); done(a, L"\\pics"); CHECK_EQ(shown(L"pics").FileAttributes, folder);
  // The drive's top is the folder that is shared. What a program gives it (robocopy: the marks of a whole disk) is taken and goes nowhere.
  a = open(L"\\", sets); before = changes(); CHECK_EQ(set(a, folder | hidden | system, created, written), 0); CHECK_EQ(info.FileAttributes, folder); CHECK_EQ(changes(), before); done(a, L"\\");
  // A store that keeps its own times and marks (a phone): the program is told those, not what it asked for.
  mem.keeps = false; a = open(L"\\bare.txt", sets); CHECK_EQ(set(a, hidden, created + 9, written + 9), 0); CHECK(info.FileAttributes == normal && info.LastWriteTime == written && info.CreationTime == created); done(a, L"\\bare.txt"); mem.keeps = true;
  // The PC does not let it be changed.
  a = open(L"\\bare.txt", sets); mem.fail["touch"] = "drive_denied"; CHECK_EQ(set(a, hidden, 0, 0), STATUS_ACCESS_DENIED); mem.fail.clear(); CHECK_EQ(shown(L"bare.txt").FileAttributes, normal); done(a, L"\\bare.txt");
  // Shared for reading only: every file shows READONLY, and a change is refused here.
  share.setReadOnly(true); CHECK_EQ(shown(L"~$report.docx").FileAttributes, readOnly | hidden | archive); CHECK_EQ(shown(L"bare.txt").FileAttributes, readOnly); CHECK_EQ(shown(L"pics").FileAttributes, folder);
  a = open(L"\\bare.txt", sets); before = changes(); CHECK_EQ(set(a, normal, 0, 0), STATUS_MEDIA_WRITE_PROTECTED); CHECK_EQ(set(a, leave, created + 1, 0), STATUS_MEDIA_WRITE_PROTECTED); CHECK_EQ(set(a, readOnly, 0, 0), 0); CHECK_EQ(changes(), before); done(a, L"\\bare.txt");
  share.setReadOnly(false); share.unmount();
}

// Where the app or the server is an older one the PC is asked what it always was, and nothing else.
void olderMarksAndTimes() {
  Mem mem; mem.second = false; FakeFsp fsp; const auto api = fsp.api(); fs::ShareFs share(api, mem, options()); std::wstring l; CHECK_EQ(share.mount(l), 0); Vol v(fsp); FSP_FSCTL_FILE_INFO info{}; PVOID c = nullptr;
  constexpr UINT64 written = 133445556667778889ULL; const UINT32 marks = FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_ARCHIVE;
  const auto log = [&] { std::lock_guard lock(mem.mutex); std::string out; for (const auto& call : mem.calls) if (call.op != Op::stat) out += std::string(wire::opName(call.op)) + detailsJson(call) + ";"; mem.calls.clear(); return out; };
  CHECK_EQ(v.answered([&](FSP_FSCTL_FILE_INFO* i) { return v.t->Create(fsp.fs, const_cast<PWSTR>(L"\\a.txt"), 0, FILE_WRITE_DATA, marks, nullptr, 0, &c, i); }, &info), 0); CHECK_EQ(info.FileAttributes, FILE_ATTRIBUTE_ARCHIVE); CHECK_EQ(v.write(c, "a", 0, &info), 0);
  CHECK(log() == "create;write;");
  CHECK_EQ(v.t->SetBasicInfo(fsp.fs, c, marks, written, 0, written, 0, &info), 0); CHECK(info.LastWriteTime == written && info.FileAttributes == FILE_ATTRIBUTE_ARCHIVE); CHECK(log() == "touch,\"modified\":" + std::to_string(fs::toUnixMs(written)) + ";");
  CHECK_EQ(v.t->SetBasicInfo(fsp.fs, c, marks, written, 0, 0, 0, &info), 0); CHECK(log().empty());
  CHECK_EQ(v.t->Overwrite(fsp.fs, c, marks, FALSE, 0, &info), 0); v.cleanup(c, L"\\a.txt", 0); v.close(c); CHECK(log() == "setsize;");
  UINT32 attr = 0; Sleep(1100); CHECK_EQ(v.sec(L"\\a.txt", &attr), 0); CHECK_EQ(attr, FILE_ATTRIBUTE_ARCHIVE); share.unmount();
}

// Windows is told how a name is spelled on the PC, whatever letters a program used.
void trueNames() {
  Mem mem; FakeFsp fsp; const auto api = fsp.api(); fs::ShareFs share(api, mem, options()); std::wstring l; CHECK_EQ(share.mount(l), 0); Vol v(fsp);
  mem.dir("Work Files"); mem.dir("Work Files/Sub"); mem.file("Work Files/Sub/Report.docx", "x"); mem.file(utf8(L"Work Files/\uD55C\uAE00 \u00C9t\u00E9.txt"), "y"); mem.file("Top.txt", "z");
  PVOID ctx = nullptr; FSP_FSCTL_FILE_INFO info{};
  const auto opened = [&](const wchar_t* asked) { CHECK_EQ(v.open(asked, &ctx, &info), 0); v.cleanup(ctx, const_cast<PWSTR>(asked), 0); v.close(ctx); return v.name; };
  const auto moved = [&](const wchar_t* from, const wchar_t* to) { CHECK_EQ(v.open(from, &ctx, &info), 0); CHECK_EQ(v.t->Rename(fsp.fs, ctx, const_cast<PWSTR>(from), const_cast<PWSTR>(to), FALSE), 0); v.close(ctx); };
  CHECK(opened(L"\\").empty());                                                                  // the root has no name of its own
  CHECK(opened(L"\\TOP.TXT") == L"\\Top.txt");
  // Each folder on the way is asked for once.
  size_t before = mem.count(Op::stat); const auto asked = [&] { const size_t now = mem.count(Op::stat), count = now - before; before = now; return count; };
  CHECK(opened(L"\\WORK FILES\\sub\\REPORT.DOCX") == L"\\Work Files\\Sub\\Report.docx"); CHECK_EQ(asked(), 3u); share.setReadOnly(false);
  CHECK(opened(L"\\work files\\SUB\\report.docx") == L"\\Work Files\\Sub\\Report.docx"); CHECK_EQ(asked(), 1u);
  CHECK(opened(L"\\work files") == L"\\Work Files" && opened(L"\\WORK FILES\\SUB") == L"\\Work Files\\Sub"); CHECK_EQ(asked(), 2u);
  CHECK(opened(L"\\WORK FILES\\SUB\\report.docx") == L"\\Work Files\\Sub\\Report.docx");
  CHECK(opened(L"\\WORK FILES\\\uD55C\uAE00 \u00C9T\u00E9.TXT") == L"\\Work Files\\\uD55C\uAE00 \u00C9t\u00E9.txt");
  // Only the letters change: the new ones are told at once. A moved folder is known by its new name, what was below it goes with it.
  moved(L"\\Top.txt", L"\\TOP.txt"); CHECK(mem.nameOf("top.txt") == "TOP.txt" && opened(L"\\top.txt") == L"\\TOP.txt");
  moved(L"\\Work Files", L"\\WORK files"); CHECK(opened(L"\\work files\\sub\\report.docx") == L"\\WORK files\\Sub\\Report.docx");
  moved(L"\\work files\\sub", L"\\Moved"); CHECK(opened(L"\\MOVED\\REPORT.docx") == L"\\Moved\\Report.docx");
  // Made here: as the program wrote it, in the folder's own letters.
  CHECK_EQ(v.create(L"\\MOVED\\New One", true, &ctx, &info), 0); v.close(ctx); CHECK(v.name == L"\\Moved\\New One" && opened(L"\\moved\\NEW ONE") == L"\\Moved\\New One");
  CHECK_EQ(v.create(L"\\moved\\new one\\a.TXT", false, &ctx, &info), 0); v.close(ctx); CHECK(v.name == L"\\Moved\\New One\\a.TXT");
  CHECK_EQ(v.create(L"\\moved\\new one\\A.txt", false, &ctx, &info), STATUS_OBJECT_NAME_COLLISION); CHECK(v.name.empty());
  // A folder deleted and made again has the letters of the new one.
  mem.nodes.erase(lowerKey("Moved/New One/a.TXT")); CHECK_EQ(v.open(L"\\Moved\\New One", &ctx, &info), 0); v.cleanup(ctx, L"\\Moved\\New One", FspCleanupDelete); v.close(ctx); CHECK(!mem.exists("Moved/New One"));
  CHECK_EQ(v.create(L"\\Moved\\NEW one", true, &ctx, &info), 0); v.close(ctx); CHECK(opened(L"\\moved\\new one") == L"\\Moved\\NEW one");
  // Somebody changes a folder's letters on the PC: what is told stays the same while something in it is open here, or the
  // windows that show it would miss its changes. Then the new ones count.
  mem.dir("Plans"); mem.dir("Plans/Old"); mem.file("Plans/Old/a.txt", "a"); PVOID held = nullptr; CHECK_EQ(v.open(L"\\plans\\old", &held, &info), 0); CHECK(v.name == L"\\Plans\\Old");
  mem.nodes[lowerKey("Plans")].name = "PLANS"; mem.nodes[lowerKey("Plans/Old")].name = "OLD"; share.setReadOnly(false);
  CHECK(opened(L"\\plans") == L"\\Plans" && opened(L"\\plans\\old") == L"\\Plans\\Old" && opened(L"\\plans\\old\\A.TXT") == L"\\Plans\\Old\\a.txt");
  v.close(held); CHECK(opened(L"\\plans") == L"\\PLANS" && opened(L"\\plans\\old\\a.txt") == L"\\PLANS\\OLD\\a.txt");
  // An answer that is another name (a short 8.3 one) is not told. Too little room: nothing is, and nothing is written past it.
  mem.nodes[lowerKey("LONGNA~1.TXT")] = mem.nodes[lowerKey("top.txt")]; mem.nodes[lowerKey("LONGNA~1.TXT")].name = "Long name.txt"; CHECK(opened(L"\\longna~1.txt") == L"\\longna~1.txt");
  { wchar_t room[4]{L'q', L'q', L'q', L'q'}; FSP_FSCTL_OPEN_FILE_INFO all{}; all.NormalizedName = room; all.NormalizedNameSize = 3 * sizeof(WCHAR); CHECK_EQ(v.t->Open(fsp.fs, const_cast<PWSTR>(L"\\top.txt"), 0, 0, &ctx, &all.FileInfo), 0); v.close(ctx); CHECK(room[0] == L'q' && room[3] == L'q' && all.NormalizedNameSize == 3 * sizeof(WCHAR)); }
  share.unmount();
}
void sizesAndTruncation() {
  Mem mem; FakeFsp fsp; const auto api = fsp.api(); fs::ShareFs share(api, mem, options()); std::wstring l; CHECK_EQ(share.mount(l), 0); Vol v(fsp);
  mem.file("f.bin", "0123456789"); PVOID ctx = nullptr; FSP_FSCTL_FILE_INFO info{};
  CHECK_EQ(v.open(L"\\f.bin", &ctx, &info), 0);
  CHECK_EQ(v.t->SetFileSize(fsp.fs, ctx, 4, FALSE, &info), 0); CHECK(mem.content("f.bin") == "0123" && info.FileSize == 4);
  CHECK_EQ(v.t->SetFileSize(fsp.fs, ctx, 8, FALSE, &info), 0); CHECK(mem.sizeOf("f.bin") == 8 && mem.content("f.bin") == std::string("0123") + std::string(4, '\0'));
  // Allocation sizes are promises: larger never extends, smaller shortens.
  CHECK_EQ(v.t->SetFileSize(fsp.fs, ctx, 1 << 20, TRUE, &info), 0); CHECK(mem.sizeOf("f.bin") == 8 && info.AllocationSize >= (1 << 20) && info.FileSize == 8);
  CHECK_EQ(v.t->SetFileSize(fsp.fs, ctx, 2, TRUE, &info), 0); CHECK(mem.sizeOf("f.bin") == 2);
  CHECK_EQ(v.t->Overwrite(fsp.fs, ctx, FILE_ATTRIBUTE_NORMAL, TRUE, 0, &info), 0); CHECK(mem.sizeOf("f.bin") == 0 && info.FileSize == 0);
  // More than 4 GiB: a sparse 6 GiB file, a ranged read near its end, a write above 4 GiB.
  v.close(ctx); mem.sparse("big.bin", 6ULL << 30); const size_t before = mem.reads;
  CHECK_EQ(v.open(L"\\big.bin", &ctx, &info), 0); CHECK_EQ(info.FileSize, 6ULL << 30); CHECK_EQ(info.AllocationSize, 6ULL << 30);
  CHECK_EQ(v.write(ctx, "TAIL", (5ULL << 30) + 100, &info), 0);
  std::string text; CHECK_EQ(v.read(ctx, text, (5ULL << 30) + 98, 8), 0); CHECK(text == std::string(2, '\0') + "TAIL" + std::string(2, '\0'));
  CHECK(mem.reads - before == 1 && mem.readBytes <= 262144);                                      // one block, not the file
  CHECK_EQ(v.read(ctx, text, 6ULL << 30, 8), STATUS_END_OF_FILE);
  CHECK_EQ(v.t->SetFileSize(fsp.fs, ctx, 5ULL << 30, FALSE, &info), 0); CHECK_EQ(mem.sizeOf("big.bin"), 5ULL << 30); CHECK_EQ(info.FileSize, 5ULL << 30);
  v.close(ctx);
  { Mem full; FakeFsp f2; fs::ShareFs s2(f2.api(), full, options()); std::wstring l2; s2.mount(l2); Vol w(f2); full.file("x", "1"); full.fail["setsize"] = "drive_no_space"; PVOID c = nullptr; FSP_FSCTL_FILE_INFO i{}; w.open(L"\\x", &c, &i); CHECK_EQ(w.t->SetFileSize(f2.fs, c, 99, FALSE, &i), STATUS_DISK_FULL); w.close(c); }
  share.unmount();
}

void readAhead() {
  Mem mem; FakeFsp fsp; const auto api = fsp.api(); auto o = options(); o.cacheBlocks = 64; fs::ShareFs share(api, mem, o); std::wstring l; CHECK_EQ(share.mount(l), 0); Vol v(fsp);
  mem.sparse("movie.bin", 40ULL << 20); PVOID ctx = nullptr; FSP_FSCTL_FILE_INFO info{}; CHECK_EQ(v.open(L"\\movie.bin", &ctx, &info), 0);
  std::string text;
  // Random 4 KiB reads (memory-mapped paging): one 256 KiB block each, repeats come from the cache.
  for (uint64_t offset : {uint64_t(1) << 20, (uint64_t(1) << 20) + 100000, (uint64_t(1) << 20) + 200000, uint64_t(9) << 20}) CHECK_EQ(v.read(ctx, text, offset, 4096), 0);
  CHECK_EQ(mem.reads.load(), 2u);                                                                    // two blocks for four reads, no read-ahead (not sequential)
  CHECK_EQ(mem.readBytes.load(), 2u * 262144);
  // A 1 MiB read goes out as four parallel block reads (the relay carries 8 at once).
  mem.delay = std::chrono::milliseconds(1); mem.together = 4; mem.peak = 0; const size_t before = mem.reads;
  CHECK_EQ(v.read(ctx, text, 20ULL << 20, 1 << 20), 0); CHECK(text.size() == (1 << 20));
  CHECK(mem.peak >= 4); CHECK_EQ(mem.reads - before, 4u);
  // Sequential reading prefetches ahead (bounded), later reads hit the cache.
  mem.delay = std::chrono::milliseconds(0); mem.together = 0;
  const size_t sequentialStart = mem.reads;
  for (uint64_t off = 24ULL << 20; off < (26ULL << 20); off += 65536) CHECK_EQ(v.read(ctx, text, off, 65536), 0);
  const size_t fetched = mem.reads - sequentialStart;
  CHECK(fetched >= 8 && fetched <= 8 + o.prefetchBlocks + 1);                                        // 2 MiB = 8 blocks, plus at most the prefetch window
  // The cache never grows past its bound, a whole-file read of 40 MiB would be 160 blocks.
  for (uint64_t off = 0; off < (16ULL << 20); off += 262144) CHECK_EQ(v.read(ctx, text, off, 4096), 0);
  CHECK(share.cachedBlocks() <= 64);
  // A write invalidates what was cached for the file.
  mem.file("small.txt", "old data"); PVOID s = nullptr; CHECK_EQ(v.open(L"\\small.txt", &s, &info), 0);
  CHECK_EQ(v.read(s, text, 0, 8), 0); CHECK(text == "old data"); FSP_FSCTL_FILE_INFO w{}; CHECK_EQ(v.write(s, "NEW", 0, &w), 0);
  CHECK_EQ(v.read(s, text, 0, 8), 0); CHECK(text == "NEW data");
  // The PC file changed behind our back: a new open sees it (cache keyed by size and time).
  v.close(s); mem.file("small.txt", "changed behind"); mem.nodes[lowerKey("small.txt")].modified = 1761399999999;
  Sleep(1100); CHECK_EQ(v.open(L"\\small.txt", &s, &info), 0); CHECK_EQ(v.read(s, text, 0, 32), 0); CHECK(text == "changed behind"); v.close(s);
  v.close(ctx); share.unmount();
}

void officePatterns(UINT32 access) {
  Mem mem; FakeFsp fsp; const auto api = fsp.api(); fs::ShareFs share(api, mem, options()); std::wstring l; CHECK_EQ(share.mount(l), 0); Vol v(fsp); v.access = access;
  mem.file("report.docx", "v1"); PVOID ctx = nullptr; FSP_FSCTL_FILE_INFO info{};
  // Word: write ~WRD0001.tmp, rename report.docx -> backup, rename the temp over report.docx.
  CHECK_EQ(v.create(L"\\~WRD0001.tmp", false, &ctx, &info), 0); CHECK_EQ(v.write(ctx, "v2 contents", 0, &info), 0); v.cleanup(ctx, L"\\~WRD0001.tmp", 0);
  CHECK_EQ(v.t->Rename(fsp.fs, ctx, const_cast<PWSTR>(L"\\~WRD0001.tmp"), const_cast<PWSTR>(L"\\report.docx"), FALSE), STATUS_OBJECT_NAME_COLLISION);
  CHECK_EQ(v.t->Rename(fsp.fs, ctx, const_cast<PWSTR>(L"\\~WRD0001.tmp"), const_cast<PWSTR>(L"\\report.docx"), TRUE), 0);
  v.close(ctx); CHECK(!mem.exists("~WRD0001.tmp") && mem.content("report.docx") == "v2 contents");
  // Reading after the replace shows the new bytes (no stale cache from the old file).
  std::string text; CHECK_EQ(v.open(L"\\report.docx", &ctx, &info), 0); CHECK_EQ(v.read(ctx, text, 0, 64), 0); CHECK(text == "v2 contents"); v.close(ctx);
  // Case-only rename.
  CHECK_EQ(v.open(L"\\report.docx", &ctx, &info), 0); CHECK_EQ(v.t->Rename(fsp.fs, ctx, const_cast<PWSTR>(L"\\report.docx"), const_cast<PWSTR>(L"\\Report.docx"), FALSE), 0); v.close(ctx);
  CHECK(mem.nameOf("report.docx") == "Report.docx");
  // Delete on close: SetDelete checks, Cleanup removes. A non-empty folder cannot go.
  mem.dir("d"); mem.file("d/inner.txt", "x");
  CHECK_EQ(v.open(L"\\d", &ctx, &info), 0); CHECK_EQ(v.t->SetDelete(fsp.fs, ctx, const_cast<PWSTR>(L"\\d"), TRUE), STATUS_DIRECTORY_NOT_EMPTY); CHECK_EQ(v.t->CanDelete(fsp.fs, ctx, const_cast<PWSTR>(L"\\d")), STATUS_DIRECTORY_NOT_EMPTY); CHECK_EQ(v.t->SetDelete(fsp.fs, ctx, const_cast<PWSTR>(L"\\d"), FALSE), 0); v.close(ctx);
  CHECK_EQ(v.open(L"\\d\\inner.txt", &ctx, &info), 0); CHECK_EQ(v.t->SetDelete(fsp.fs, ctx, const_cast<PWSTR>(L"\\d\\inner.txt"), TRUE), 0); CHECK(mem.exists("d/inner.txt")); v.cleanup(ctx, L"\\d\\inner.txt", FspCleanupDelete); v.close(ctx); CHECK(!mem.exists("d/inner.txt"));
  CHECK_EQ(v.open(L"\\d", &ctx, &info), 0); CHECK_EQ(v.t->SetDelete(fsp.fs, ctx, const_cast<PWSTR>(L"\\d"), TRUE), 0); v.cleanup(ctx, L"\\d", FspCleanupDelete); v.close(ctx); CHECK(!mem.exists("d"));
  // Create with delete-on-close for a temp file (the whole life of the file is Create .. Cleanup(delete)).
  CHECK_EQ(v.create(L"\\temp.tmp", false, &ctx, &info), 0); CHECK_EQ(v.write(ctx, "scratch", 0, &info), 0); CHECK_EQ(v.t->SetDelete(fsp.fs, ctx, const_cast<PWSTR>(L"\\temp.tmp"), TRUE), 0); const size_t flushes = mem.flushes; v.cleanup(ctx, L"\\temp.tmp", FspCleanupDelete); v.close(ctx);
  CHECK(!mem.exists("temp.tmp") && mem.flushes == flushes);
  // Renaming a folder keeps its content reachable under the new name.
  mem.dir("old"); mem.file("old/a.txt", "A"); CHECK_EQ(v.open(L"\\old", &ctx, &info), 0); CHECK_EQ(v.t->Rename(fsp.fs, ctx, const_cast<PWSTR>(L"\\old"), const_cast<PWSTR>(L"\\new"), FALSE), 0); v.close(ctx);
  CHECK(mem.exists("new/a.txt") && !mem.exists("old/a.txt"));
  CHECK_EQ(v.open(L"\\new\\a.txt", &ctx, &info), 0); v.close(ctx);
  // Rename onto an existing folder / of a missing file / of the root is refused.
  mem.dir("x1"); mem.dir("x2"); CHECK_EQ(v.open(L"\\x1", &ctx, &info), 0); CHECK_EQ(v.t->Rename(fsp.fs, ctx, const_cast<PWSTR>(L"\\x1"), const_cast<PWSTR>(L"\\x2"), TRUE), STATUS_FILE_IS_A_DIRECTORY); CHECK_EQ(v.t->Rename(fsp.fs, ctx, const_cast<PWSTR>(L"\\"), const_cast<PWSTR>(L"\\x3"), FALSE), STATUS_OBJECT_NAME_INVALID); v.close(ctx);
  share.unmount();
}

// A program that opens a file to write it hears at once that a program on the PC keeps the file for itself, as on a local disk: Office
// looks for that when it opens a document, and then offers to open it read-only. Its first save would be too late. Only the PC knows,
// and only at that moment, so it is asked each time; an opening that writes nothing asks nothing.
void filesInUse() {
  Mem mem; FakeFsp fsp; const auto api = fsp.api(); auto o = options(); o.fileInfoTimeoutMs = 60000; fs::ShareFs share(api, mem, o); std::wstring l; CHECK_EQ(share.mount(l), 0); Vol v(fsp);
  const UINT32 reads = FILE_READ_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE, others = reads | FILE_WRITE_ATTRIBUTES | FILE_WRITE_EA | DELETE | WRITE_DAC;
  const std::vector<UINT32> writes{FILE_WRITE_DATA, FILE_APPEND_DATA, reads | FILE_WRITE_DATA, others | FILE_WRITE_DATA | FILE_APPEND_DATA};
  const wchar_t* const plan = L"\\work\\plan.xlsx"; const std::string first = "open on the PC", then = "closed on the PC, and longer by now";
  mem.dir("work"); mem.file("work/plan.xlsx", first); PVOID a = nullptr, b = nullptr; FSP_FSCTL_FILE_INFO info{}; std::string text; UINT32 attr = 0;
  const auto asked = [&] { std::lock_guard lock(mem.mutex); return size_t(std::count_if(mem.calls.begin(), mem.calls.end(), [](const Call& c) { return c.write; })); };
  const auto opened = [&](const wchar_t* name, UINT32 access) { v.access = access; const NTSTATUS status = v.open(name, &a, &info); if (!status) { v.cleanup(a, name, 0); v.close(a); } return status; };
  CHECK_EQ(v.sec(plan, &attr), 0); mem.held = {"work/plan.xlsx"}; size_t before = asked();
  for (const UINT32 access : writes) { CHECK_EQ(opened(plan, access), STATUS_SHARING_VIOLATION); CHECK_EQ(asked(), ++before); }
  for (const UINT32 access : {reads, others, UINT32(0)}) CHECK_EQ(opened(plan, access), 0);
  CHECK_EQ(opened(L"\\work", reads | FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY), 0);                   // the same bits, which mean something else of a folder
  CHECK_EQ(opened(L"\\none.txt", FILE_WRITE_DATA), STATUS_OBJECT_NAME_NOT_FOUND); CHECK_EQ(asked(), before);
  v.access = reads; CHECK_EQ(v.open(plan, &a, &info), 0); CHECK_EQ(v.read(a, text, 0, 100), 0); CHECK(text == first); v.close(a);
  // Closed on the PC, and changed before that: it opens at once and as it is now, though what was known of it is not old yet. The
  // answer is the newest look at the file, and the next lookup asks no more.
  mem.held.clear(); mem.file("work/plan.xlsx", then); CHECK_EQ(opened(plan, FILE_WRITE_DATA), 0); CHECK_EQ(info.FileSize, then.size()); CHECK_EQ(asked(), ++before);
  const size_t looks = mem.count(Op::stat); CHECK_EQ(opened(plan, reads), 0); CHECK_EQ(info.FileSize, then.size()); CHECK_EQ(mem.count(Op::stat), looks);
  // Any other answer of the PC is told as well, and only "not there" is remembered.
  for (const auto& [code, status] : std::map<std::string, NTSTATUS>{{"drive_denied", STATUS_ACCESS_DENIED}, {"drive_read_only", STATUS_MEDIA_WRITE_PROTECTED}, {"drive_unavailable", STATUS_NETWORK_NAME_DELETED}, {"drive_timeout", STATUS_IO_TIMEOUT}, {"drive_io_failed", STATUS_UNEXPECTED_IO_ERROR}}) {
    mem.fail["stat"] = code; CHECK_EQ(opened(plan, FILE_WRITE_DATA), status); mem.fail.clear(); CHECK_EQ(v.sec(plan, &attr), 0); }
  mem.nodes.erase("work/plan.xlsx"); CHECK_EQ(opened(plan, FILE_WRITE_DATA), STATUS_OBJECT_NAME_NOT_FOUND); CHECK_EQ(v.sec(plan, &attr), STATUS_OBJECT_NAME_NOT_FOUND);
  mem.file("work/plan.xlsx", first); share.setReadOnly(false); CHECK_EQ(opened(plan, FILE_WRITE_DATA), 0);
  // The desktop is not in its own way: two programs write one file, and a new one takes its name meanwhile. Making a file asks nothing.
  v.access = others | FILE_WRITE_DATA | FILE_APPEND_DATA; CHECK_EQ(v.open(plan, &a, &info), 0); CHECK_EQ(v.open(L"\\WORK\\Plan.XLSX", &b, &info), 0);
  CHECK_EQ(v.write(a, "1", 0, &info), 0); CHECK_EQ(v.write(b, "2", 1, &info), 0); CHECK(mem.content("work/plan.xlsx") == "12" + first.substr(2)); before = asked(); PVOID c = nullptr;
  CHECK_EQ(v.create(L"\\work\\new.tmp", false, &c, &info), 0); CHECK_EQ(v.write(c, "new", 0, &info), 0); CHECK_EQ(v.t->Rename(fsp.fs, c, const_cast<PWSTR>(L"\\work\\new.tmp"), const_cast<PWSTR>(plan), TRUE), 0); CHECK_EQ(asked(), before);
  v.close(c); v.close(a); v.close(b); CHECK(mem.content("work/plan.xlsx") == "new"); CHECK_EQ(opened(plan, FILE_WRITE_DATA), 0); CHECK_EQ(asked(), ++before);
  // Shared for reading only: Windows itself refuses by the mark it is shown. An older app cannot say: the first write tells, as before.
  mem.held = {"work/plan.xlsx"}; share.setReadOnly(true); CHECK_EQ(opened(plan, FILE_WRITE_DATA), 0); share.setReadOnly(false);
  mem.second = false; for (const UINT32 access : writes) CHECK_EQ(opened(plan, access), 0); CHECK_EQ(asked(), before);
  share.unmount();
}

// A deletion the PC would refuse says so to the program, before anything is gone: Windows shows its own message, and what was cut
// out of the share is not lost. The answer is the PC's, asked when a program deletes and at no other time.
void refusedDeletions() {
  Mem mem; FakeFsp fsp; const auto api = fsp.api(); auto o = options(); o.callTimeout = std::chrono::milliseconds(300); fs::ShareFs share(api, mem, o); std::wstring l; CHECK_EQ(share.mount(l), 0); Vol v(fsp);
  mem.dir("work"); mem.file("work/plan.xlsx", "open on the PC"); mem.dir("work/empty"); PVOID ctx = nullptr; FSP_FSCTL_FILE_INFO info{};
  // As DeleteFile and RemoveDirectory do it: open, ask, close; the last close deletes only when the answer was yes.
  const auto erased = [&](const wchar_t* name) {
    const NTSTATUS opened = v.open(name, &ctx, &info); if (opened) return opened;
    const NTSTATUS status = v.t->SetDelete(fsp.fs, ctx, const_cast<PWSTR>(name), TRUE);
    v.cleanup(ctx, name, status ? 0 : FspCleanupDelete); v.close(ctx); return status; };
  UINT32 attr = 0; CHECK_EQ(v.sec(L"\\work\\plan.xlsx", &attr), 0); CHECK_EQ(v.open(L"\\work", &ctx, &info), 0); (void)v.list(ctx); v.cleanup(ctx, L"\\work", 0); v.close(ctx);
  CHECK_EQ(v.open(L"\\work\\plan.xlsx", &ctx, &info), 0); CHECK_EQ(v.t->SetDelete(fsp.fs, ctx, const_cast<PWSTR>(L"\\work\\plan.xlsx"), FALSE), 0); v.cleanup(ctx, L"\\work\\plan.xlsx", 0); v.close(ctx);
  CHECK_EQ(mem.count(Op::deletable), 0u);
  mem.held = {"work/plan.xlsx", "work/empty"};
  CHECK_EQ(erased(L"\\work\\plan.xlsx"), STATUS_SHARING_VIOLATION); CHECK_EQ(erased(L"\\work\\empty"), STATUS_SHARING_VIOLATION);
  CHECK(mem.count(Op::remove) == 0 && mem.content("work/plan.xlsx") == "open on the PC" && mem.exists("work/empty"));
  // The program on the PC closed them.
  mem.held.clear(); CHECK_EQ(erased(L"\\work"), STATUS_DIRECTORY_NOT_EMPTY);
  CHECK_EQ(erased(L"\\work\\plan.xlsx"), 0); CHECK(!mem.exists("work/plan.xlsx")); CHECK_EQ(erased(L"\\work\\empty"), 0); CHECK_EQ(erased(L"\\work"), 0); CHECK(!mem.exists("work"));
  // Every other answer of the PC is told too; what is gone there already is deleted.
  mem.file("a.txt", "a"); for (const auto& [code, status] : std::map<std::string, NTSTATUS>{{"drive_denied", STATUS_ACCESS_DENIED}, {"drive_unavailable", STATUS_NETWORK_NAME_DELETED}, {"drive_read_only", STATUS_MEDIA_WRITE_PROTECTED}, {"drive_io_failed", STATUS_UNEXPECTED_IO_ERROR}}) { mem.fail["deletable"] = code; CHECK_EQ(erased(L"\\a.txt"), status); CHECK(mem.exists("a.txt")); }
  mem.fail["deletable"] = "drive_not_found"; CHECK_EQ(erased(L"\\a.txt"), 0); mem.fail.clear(); CHECK(!mem.exists("a.txt"));
  mem.file("b.txt", "b"); CHECK_EQ(v.open(L"\\b.txt", &ctx, &info), 0); mem.hold = true; CHECK_EQ(v.t->SetDelete(fsp.fs, ctx, const_cast<PWSTR>(L"\\b.txt"), TRUE), STATUS_IO_TIMEOUT); mem.hold = false; v.cleanup(ctx, L"\\b.txt", 0); v.close(ctx); CHECK(mem.exists("b.txt"));
  // An older app cannot say: a file is taken at its word as before, a folder by its listing.
  mem.second = false; mem.dir("old"); mem.file("old/c.txt", "c"); CHECK_EQ(erased(L"\\old"), STATUS_DIRECTORY_NOT_EMPTY); CHECK_EQ(erased(L"\\old\\c.txt"), 0); CHECK_EQ(erased(L"\\old"), 0); CHECK(!mem.exists("old"));
  share.unmount();
}

// The PC gets to the next `later` deletions only on release(): until then they are on their way.
class LateDeletions final : public Backend {
 public:
  explicit LateDeletions(Mem& pc) : pc_(pc) {}
  std::atomic<size_t> later{0};
  std::future<Result> submit(Call call) override {
    std::lock_guard lock(mutex_); if (call.op != Op::remove || !later) return pc_.submit(std::move(call));
    --later; waiting_.emplace_back(std::move(call), std::promise<Result>()); return waiting_.back().second.get_future();
  }
  size_t waiting() { std::lock_guard lock(mutex_); return waiting_.size(); }
  void release() { std::lock_guard lock(mutex_); for (auto& [call, promise] : waiting_) promise.set_value(pc_.submit(std::move(call)).get()); waiting_.clear(); }
 private:
  Mem& pc_; std::mutex mutex_; std::vector<std::pair<Call, std::promise<Result>>> waiting_;
};
// Once the PC has agreed to a deletion the program goes on without waiting for it, so asking first costs no time. What has to do
// with the name does wait: nobody finds the file there, and nothing new is taken for it.
void deletionsLeftBehind() {
  Mem mem; LateDeletions link(mem); FakeFsp fsp; const auto api = fsp.api(); auto o = options(); o.callTimeout = std::chrono::seconds(2); fs::ShareFs share(api, link, o); std::wstring l; CHECK_EQ(share.mount(l), 0); Vol v(fsp);
  PVOID ctx = nullptr; FSP_FSCTL_FILE_INFO info{}; UINT32 attr = 0;
  const auto erased = [&](std::wstring name) {
    PVOID c = nullptr; FSP_FSCTL_FILE_INFO i{}; const NTSTATUS opened = v.open(name.c_str(), &c, &i); if (opened) return opened;
    const NTSTATUS status = v.t->SetDelete(fsp.fs, c, name.data(), TRUE); v.cleanup(c, name.c_str(), status ? 0 : FspCleanupDelete); v.close(c); return status; };
  // Runs `action` with deletions on their way, which the PC gets to a moment later. True: it had to wait for them.
  const auto waited = [&](const std::function<void()>& action) {
    std::atomic<bool> done{false}; std::thread thread([&] { action(); done = true; }); Sleep(150); const bool was = !done; link.release(); thread.join(); return was; };
  mem.dir("d"); mem.dir("d/sub"); mem.dir("e"); for (const char* name : {"d/a.txt", "d/b.txt", "d/g.txt", "d/sub/c.txt", "e/x.txt"}) mem.file(name, "1");
  link.later = 1; const auto start = Clock::now(); CHECK_EQ(erased(L"\\d\\a.txt"), 0);
  CHECK_EQ(erased(L"\\d\\b.txt"), 0); CHECK_EQ(v.sec(L"\\e\\x.txt", &attr), 0);                                                     // the next file, another folder
  CHECK(Clock::now() - start < std::chrono::seconds(1)); CHECK(link.waiting() == 1 && mem.exists("d/a.txt") && !mem.exists("d/b.txt"));
  CHECK(waited([&] { CHECK_EQ(v.create(L"\\D\\A.txt", false, &ctx, &info), 0); v.close(ctx); }));                                    // the name again, in other letters
  CHECK(mem.exists("d/a.txt") && mem.sizeOf("d/a.txt") == 0);
  link.later = 1; CHECK_EQ(erased(L"\\d\\a.txt"), 0); CHECK(waited([&] { CHECK_EQ(v.sec(L"\\d\\a.txt", &attr), STATUS_OBJECT_NAME_NOT_FOUND); }));   // is it gone?
  std::vector<std::wstring> names; link.later = 1; CHECK_EQ(erased(L"\\d\\g.txt"), 0);
  CHECK(waited([&] { CHECK_EQ(v.open(L"\\d", &ctx, &info), 0); names = v.list(ctx); v.close(ctx); })); CHECK(names == (std::vector<std::wstring>{L".", L"..", L"sub"}));
  link.later = 1; CHECK_EQ(erased(L"\\d\\sub\\c.txt"), 0); CHECK(waited([&] { CHECK_EQ(erased(L"\\d\\sub"), 0); })); CHECK(!mem.exists("d/sub"));           // a folder whose last file goes
  // As some programs save: the old file goes, the new one takes its name. Any other new name waits too.
  mem.file("d/new.txt", "2"); mem.file("d/old.txt", "1"); link.later = 1; CHECK_EQ(erased(L"\\d\\old.txt"), 0);
  CHECK(waited([&] { CHECK_EQ(v.open(L"\\d\\new.txt", &ctx, &info), 0); CHECK_EQ(v.t->Rename(fsp.fs, ctx, const_cast<PWSTR>(L"\\d\\new.txt"), const_cast<PWSTR>(L"\\d\\old.txt"), FALSE), 0); v.close(ctx); }));
  CHECK(mem.content("d/old.txt") == "2" && !mem.exists("d/new.txt"));
  link.later = 1; CHECK_EQ(erased(L"\\d\\old.txt"), 0); CHECK(waited([&] { CHECK_EQ(v.create(L"\\e\\other.txt", false, &ctx, &info), 0); v.close(ctx); })); CHECK(!mem.exists("d/old.txt") && mem.exists("e/other.txt"));
  // Eight at a time and no more. One the PC was not asked about, with an older app, is waited for as ever.
  for (int i = 0; i < 9; ++i) mem.file("e/" + std::to_string(i), "1");
  link.later = 8; for (int i = 0; i < 8; ++i) CHECK_EQ(erased(L"\\e\\" + std::to_wstring(i)), 0);
  CHECK_EQ(link.waiting(), 8u); CHECK(waited([&] { CHECK_EQ(erased(L"\\e\\8"), 0); })); CHECK(!mem.exists("e/0") && !mem.exists("e/8"));
  mem.second = false; link.later = 1; CHECK(waited([&] { CHECK_EQ(erased(L"\\e\\x.txt"), 0); })); CHECK(!mem.exists("e/x.txt")); mem.second = true;
  // The volume goes at once all the same. When the PC does not get to a deletion in time, its name is not given out meanwhile.
  mem.file("s.txt", "1"); link.later = 1; CHECK_EQ(erased(L"\\s.txt"), 0); const auto end = Clock::now(); share.unmount(); CHECK(Clock::now() - end < std::chrono::seconds(1)); link.release(); CHECK(!mem.exists("s.txt"));
  o.callTimeout = std::chrono::milliseconds(200); fs::ShareFs slow(api, link, o); CHECK_EQ(slow.mount(l), 0); Vol w(fsp); mem.file("s.txt", "1"); link.later = 1;
  CHECK_EQ(w.open(L"\\s.txt", &ctx, &info), 0); CHECK_EQ(w.t->SetDelete(fsp.fs, ctx, const_cast<PWSTR>(L"\\s.txt"), TRUE), 0); w.cleanup(ctx, L"\\s.txt", FspCleanupDelete); w.close(ctx);
  const size_t made = mem.count(Op::create); CHECK_EQ(w.create(L"\\s.txt", false, &ctx, &info), STATUS_IO_TIMEOUT); CHECK_EQ(mem.count(Op::create), made);
  link.release(); CHECK_EQ(w.create(L"\\s.txt", false, &ctx, &info), 0); w.close(ctx); slow.unmount();
}

void directories() {
  Mem mem; FakeFsp fsp; const auto api = fsp.api(); fs::ShareFs share(api, mem, options()); std::wstring l; CHECK_EQ(share.mount(l), 0); Vol v(fsp);
  mem.dir("pics"); const std::vector<std::string> names{"a.jpg", "B.jpg", utf8(L"\uD55C\uAE00.png"), "c d.txt", "e", "f", "g"};
  for (const auto& n : names) mem.file("pics/" + n, "1");
  mem.dir("pics/sub");
  PVOID ctx = nullptr; FSP_FSCTL_FILE_INFO info{}; CHECK_EQ(v.open(L"\\pics", &ctx, &info), 0);
  bool ok = false; auto listed = v.list(ctx, &ok); CHECK(ok);
  std::set<std::wstring> got(listed.begin(), listed.end()); CHECK(got.count(L".") && got.count(L"..") && got.count(L"a.jpg") && got.count(L"B.jpg") && got.count(L"\uD55C\uAE00.png") && got.count(L"sub") && got.size() == names.size() + 3);
  CHECK_EQ(mem.count(Op::list), 3u);                                                                // 8 entries, 3 per page: three requests, no more
  // Paging through a small buffer (several ReadDirectory calls, marker driven) gives each entry once.
  auto paged = v.list(ctx, &ok, 400); CHECK(ok && std::set<std::wstring>(paged.begin(), paged.end()).size() == paged.size() && paged.size() == listed.size());
  v.close(ctx);
  // The root has no dot entries.
  CHECK_EQ(v.open(L"\\", &ctx, &info), 0); auto root = v.list(ctx, &ok); CHECK(ok && std::set<std::wstring>(root.begin(), root.end()) == std::set<std::wstring>{L"pics"}); v.close(ctx);
  // Failures surface; the listing is refreshed on a new enumeration once the cached one is older than FileInfoTimeout (the bound
  // WinFsp's own directory cache has too).
  Sleep(1100);
  CHECK_EQ(v.open(L"\\pics", &ctx, &info), 0); mem.fail["list"] = "drive_io_failed"; { auto none = v.list(ctx, &ok); CHECK(!ok); } mem.fail.clear();
  mem.file("pics/late.txt", "1"); auto fresh = v.list(ctx, &ok); CHECK(ok && std::count(fresh.begin(), fresh.end(), std::wstring(L"late.txt")) == 1); v.close(ctx);
  // 20,000+ entries are capped (the client does the same).
  Mem many; FakeFsp f2; fs::ShareFs s2(f2.api(), many, options("big")); std::wstring l2; s2.mount(l2); Vol w(f2); many.page = 256; many.dir("d");
  for (int i = 0; i < 700; ++i) many.file("d/f" + std::to_string(i), "");
  PVOID c2 = nullptr; w.open(L"\\d", &c2, &info); auto all = w.list(c2, &ok, 1 << 20); CHECK(ok && all.size() == 702); w.close(c2);
  share.unmount();
}

void readOnlyShare() {
  Mem mem; FakeFsp fsp; const auto api = fsp.api(); fs::ShareFs share(api, mem, options("pics", true)); std::wstring l; CHECK_EQ(share.mount(l), 0); Vol v(fsp);
  mem.file("a.txt", "abc"); PVOID ctx = nullptr; FSP_FSCTL_FILE_INFO info{}; std::string text;
  CHECK_EQ(v.open(L"\\a.txt", &ctx, &info), 0); CHECK((info.FileAttributes & FILE_ATTRIBUTE_READONLY) != 0); CHECK_EQ(v.read(ctx, text, 0, 3), 0); CHECK(text == "abc");
  CHECK_EQ(v.write(ctx, "z", 0, &info), STATUS_MEDIA_WRITE_PROTECTED);
  CHECK_EQ(v.t->SetFileSize(fsp.fs, ctx, 0, FALSE, &info), STATUS_MEDIA_WRITE_PROTECTED);
  CHECK_EQ(v.t->Overwrite(fsp.fs, ctx, 0, FALSE, 0, &info), STATUS_MEDIA_WRITE_PROTECTED);
  CHECK_EQ(v.t->SetDelete(fsp.fs, ctx, const_cast<PWSTR>(L"\\a.txt"), TRUE), STATUS_MEDIA_WRITE_PROTECTED);
  CHECK_EQ(v.t->Rename(fsp.fs, ctx, const_cast<PWSTR>(L"\\a.txt"), const_cast<PWSTR>(L"\\b.txt"), FALSE), STATUS_MEDIA_WRITE_PROTECTED);
  CHECK_EQ(v.t->SetBasicInfo(fsp.fs, ctx, 0, 0, 0, fs::toFileTime(1700000000000), 0, &info), STATUS_MEDIA_WRITE_PROTECTED);
  PVOID other = nullptr; CHECK_EQ(v.create(L"\\n.txt", false, &other, &info), STATUS_MEDIA_WRITE_PROTECTED); CHECK_EQ(v.create(L"\\nd", true, &other, &info), STATUS_MEDIA_WRITE_PROTECTED);
  CHECK(mem.count(Op::write) == 0 && mem.count(Op::create) == 0 && mem.count(Op::setsize) == 0 && mem.count(Op::rename) == 0 && mem.count(Op::remove) == 0 && mem.count(Op::touch) == 0);   // refused here, nothing reaches the relay
  v.cleanup(ctx, L"\\a.txt", 0); CHECK_EQ(mem.flushes.load(), 0u);
  // The switch in the client changes it live: writable now, read-only again later.
  share.setReadOnly(false); CHECK_EQ(v.write(ctx, "z", 0, &info), 0); CHECK(mem.content("a.txt") == "zbc");
  share.setReadOnly(true); CHECK_EQ(v.write(ctx, "y", 0, &info), STATUS_MEDIA_WRITE_PROTECTED);
  // The broker's own refusal (a stale flag) is reported the same way.
  share.setReadOnly(false); mem.fail["write"] = "drive_read_only"; CHECK_EQ(v.write(ctx, "y", 0, &info), STATUS_MEDIA_WRITE_PROTECTED);
  v.close(ctx); share.unmount();
}

// The PC takes some parts of a write and refuses another. The program hears why, never "fewer bytes": hardly any looks at the count, and
// its file would end early without a word. Which parts are there only the PC knows, so whoever looks next is told what it says.
class RefusedPart final : public Backend {
 public:
  explicit RefusedPart(Mem& pc) : pc_(pc) {}
  std::atomic<int> part{0};  // the n-th write from now on finds the disk full
  std::future<Result> submit(Call call) override { if (call.op == Op::write && part && !--part) return readyResult("drive_no_space"); return pc_.submit(std::move(call)); }
 private:
  Mem& pc_;
};
void refusedWrites() {
  Mem mem; RefusedPart link(mem); FakeFsp fsp; const auto api = fsp.api(); auto o = options(); o.fileInfoTimeoutMs = 60000; fs::ShareFs share(api, link, o); std::wstring l; CHECK_EQ(share.mount(l), 0); Vol v(fsp);
  const std::string bytes(size_t(chunkBytes) * 8, 'X'); FSP_FSCTL_FILE_INFO info{}, seen{}; PVOID a = nullptr, b = nullptr; ULONG done = 0;
  // Every way to learn the size, each as the first look after the failure.
  const std::vector<std::pair<const char*, std::function<uint64_t(PVOID)>>> looks{
    {"GetFileInfo", [&](PVOID c) { CHECK_EQ(v.t->GetFileInfo(fsp.fs, c, &seen), 0); return seen.FileSize; }},
    {"Flush", [&](PVOID c) { CHECK_EQ(v.t->Flush(fsp.fs, c, &seen), 0); return seen.FileSize; }},
    {"SetBasicInfo", [&](PVOID c) { CHECK_EQ(v.t->SetBasicInfo(fsp.fs, c, INVALID_FILE_ATTRIBUTES, 0, 0, 0, 0, &seen), 0); return seen.FileSize; }},
    {"SetFileSize", [&](PVOID c) { CHECK_EQ(v.t->SetFileSize(fsp.fs, c, 1 << 30, TRUE, &seen), 0); return seen.FileSize; }},
    {"Read", [&](PVOID c) { std::string text; CHECK_EQ(v.read(c, text, 0, ULONG(bytes.size())), 0); return UINT64(text.size()); }},
    {"Write", [&](PVOID c) { CHECK_EQ(v.write(c, "Y", 0, &seen), 0); return seen.FileSize; }}};
  for (const int refused : {3, 1, 8}) for (const auto& [how, look] : looks) for (const bool other : {false, true}) {
    mem.file("copy.bin", ""); share.setReadOnly(false); CHECK_EQ(v.open(L"\\copy.bin", &a, &info), 0); CHECK_EQ(v.open(L"\\COPY.BIN", &b, &info), 0);
    link.part = refused; done = 99; CHECK_EQ(v.write(a, bytes, 0, &info, false, false, &done), STATUS_DISK_FULL); CHECK_EQ(done, 0u);
    const UINT64 there = mem.sizeOf("copy.bin"), shown = look(other ? b : a); CHECK(there > 0);
    if (shown != there) std::cerr << "  part " << refused << ", " << how << (other ? ", the other handle" : "") << ": " << shown << " shown, " << there << " on the PC\n";
    CHECK(shown == there);
    v.close(a); v.close(b);
  }
  // Parts of it are there: a flush of the volume still includes the file. With room again the same write is whole.
  mem.file("copy.bin", ""); share.setReadOnly(false); CHECK_EQ(v.open(L"\\copy.bin", &a, &info), 0); link.part = 3; CHECK_EQ(v.write(a, bytes, 0, &info), STATUS_DISK_FULL);
  const size_t flushed = mem.flushes; CHECK_EQ(v.t->Flush(fsp.fs, nullptr, &info), 0); CHECK_EQ(mem.flushes.load(), flushed + 1);
  CHECK_EQ(v.write(a, bytes, 0, &info, false, false, &done), 0); CHECK(done == bytes.size() && info.FileSize == bytes.size() && mem.content("copy.bin") == bytes);
  v.close(a); share.unmount();
}

void failuresAndRevocation() {
  Mem mem; FakeFsp fsp; const auto api = fsp.api(); auto o = options(); o.callTimeout = std::chrono::milliseconds(150); fs::ShareFs share(api, mem, o); std::wstring l; CHECK_EQ(share.mount(l), 0); Vol v(fsp);
  mem.file("f.txt", "data"); PVOID ctx = nullptr; FSP_FSCTL_FILE_INFO info{}; std::string text; UINT32 attr = 0;
  CHECK_EQ(v.open(L"\\f.txt", &ctx, &info), 0);
  // The PC went away (relay closed): never a hang, a network error.
  mem.fail["read"] = "drive_unavailable"; CHECK_EQ(v.read(ctx, text, 0, 4), STATUS_NETWORK_NAME_DELETED);
  mem.fail["read"] = "drive_not_found"; CHECK_EQ(v.read(ctx, text, 0, 4), STATUS_FILE_INVALID);          // the folder or file vanished mid-read
  mem.fail["read"] = "drive_io_failed"; CHECK_EQ(v.read(ctx, text, 0, 4), STATUS_UNEXPECTED_IO_ERROR);
  mem.fail["read"] = "drive_denied"; CHECK_EQ(v.read(ctx, text, 0, 4), STATUS_ACCESS_DENIED);
  mem.fail.clear(); CHECK_EQ(v.read(ctx, text, 0, 4), 0); CHECK(text == "data");                          // the failed block was dropped, a retry works
  mem.fail["write"] = "drive_unavailable"; CHECK_EQ(v.write(ctx, "x", 0, &info), STATUS_NETWORK_NAME_DELETED); mem.fail.clear();
  mem.fail["stat"] = "drive_io_failed"; share.setReadOnly(false); Sleep(1100); CHECK_EQ(v.sec(L"\\f.txt", &attr), STATUS_UNEXPECTED_IO_ERROR); mem.fail.clear(); Sleep(10); CHECK_EQ(v.sec(L"\\f.txt", &attr), 0);   // errors are not cached
  // An unanswered request ends with a timeout, not a hang.
  mem.file("g.txt", "q"); mem.hold = true; const auto start = Clock::now(); CHECK_EQ(v.sec(L"\\g.txt", &attr), STATUS_IO_TIMEOUT); CHECK(Clock::now() - start < std::chrono::seconds(3)); mem.hold = false;
  // Revocation in the middle of a read: the drive is removed first, calls in flight finish, later ones fail fast.
  mem.sparse("long.bin", 3ULL << 20); PVOID big = nullptr; CHECK_EQ(v.open(L"\\long.bin", &big, &info), 0);
  { auto o2 = options("slow"); o2.callTimeout = std::chrono::seconds(5); Mem slowMem; slowMem.sparse("x.bin", 1 << 20); slowMem.delay = std::chrono::milliseconds(200); FakeFsp f2; fs::ShareFs slow(f2.api(), slowMem, o2); std::wstring l2; CHECK_EQ(slow.mount(l2), 0); Vol w(f2);
    PVOID c = nullptr; CHECK_EQ(w.open(L"\\x.bin", &c, &info), 0);
    std::thread reader([&] { std::string t; (void)w.read(c, t, 0, 1 << 20); });
    Sleep(50); const auto begin = Clock::now(); slow.unmount(); CHECK(Clock::now() - begin < std::chrono::seconds(4));
    reader.join();   // the volume is gone: only the share object answers now, and it answers at once
    auto* file = static_cast<fs::ShareFs::File*>(c); std::string t(4, '\0'); ULONG got = 0; PVOID made = nullptr; FSP_FSCTL_VOLUME_INFO vi{};
    CHECK_EQ(slow.read(file, t.data(), 0, 4, &got), STATUS_NETWORK_NAME_DELETED); CHECK_EQ(slow.getFileInfo(file, &info), STATUS_NETWORK_NAME_DELETED);
    CHECK_EQ(slow.create(const_cast<PWSTR>(L"\\n"), 0, 0, 0, nullptr, 0, &made, &info), STATUS_NETWORK_NAME_DELETED); CHECK_EQ(slow.getVolumeInfo(&vi), STATUS_NETWORK_NAME_DELETED);
    slow.close(file); }
  v.close(big); v.close(ctx); share.unmount();
}

void cachesAndIdentity() {
  Mem mem; FakeFsp fsp; const auto api = fsp.api(); fs::ShareFs share(api, mem, options()); std::wstring l; CHECK_EQ(share.mount(l), 0); Vol v(fsp);
  mem.file("a.txt", "1"); UINT32 attr = 0; PVOID ctx = nullptr; FSP_FSCTL_FILE_INFO info{};
  CHECK_EQ(v.sec(L"\\a.txt", &attr), 0); CHECK_EQ(v.open(L"\\a.txt", &ctx, &info), 0); v.close(ctx); CHECK_EQ(v.sec(L"\\a.txt", &attr), 0);
  CHECK_EQ(share.statCalls.load(), 1u);                                                                 // lookup + open + lookup: one round trip inside the timeout
  CHECK_EQ(v.sec(L"\\none.txt", &attr), STATUS_OBJECT_NAME_NOT_FOUND); CHECK_EQ(v.sec(L"\\none.txt", &attr), STATUS_OBJECT_NAME_NOT_FOUND); CHECK_EQ(share.statCalls.load(), 2u);
  CHECK_EQ(v.create(L"\\none.txt", false, &ctx, &info), 0); v.close(ctx); CHECK_EQ(v.sec(L"\\none.txt", &attr), 0);   // a create clears the negative answer
  Sleep(1100); const size_t before = share.statCalls; CHECK_EQ(v.sec(L"\\a.txt", &attr), 0); CHECK_EQ(share.statCalls.load(), before + 1);   // expired
  // Unicode and long paths round trip.
  std::string deep; std::wstring wdeep; for (int i = 0; i < 6; ++i) { deep += (i ? "/" : "") + std::string(60, char('a' + i)); wdeep += L"\\" + std::wstring(60, wchar_t(L'a' + i)); mem.dir(deep); }
  mem.file(deep + "/" + utf8(L"\uD55C\uAE00 \uD30C\uC77C.txt"), "x"); CHECK_EQ(v.open((wdeep + L"\\\uD55C\uAE00 \uD30C\uC77C.txt").c_str(), &ctx, &info), 0); v.close(ctx);
  CHECK_EQ(v.sec((wdeep + L"\\" + std::wstring(256, L'z')).c_str(), &attr), STATUS_OBJECT_NAME_INVALID);
  share.unmount();
}

// The PC answers at once, but the answers of the next `holdNext[op]` requests of an op are delivered only on release(): a reply
// that was produced before something else happened and arrives after it.
class Delayed final : public Backend {
 public:
  explicit Delayed(Mem& pc) : pc_(pc) {}
  std::map<Op, size_t> holdNext;
  void holding(Op op) { std::lock_guard lock(mutex_); holdNext[op] = 1; }  // while other threads ask
  std::function<void(const Call&)> before;  // what happens on the desktop between a question and the PC's answer
  std::function<void(const Call&, Result&)> after;  // another answer than the PC's
  std::future<Result> submit(Call call) override {
    if (before) before(call);
    Result result = pc_.submit(call).get(); auto promise = std::make_shared<std::promise<Result>>(); auto future = promise->get_future(); if (after) after(call, result);
    std::lock_guard lock(mutex_);
    if (auto found = holdNext.find(call.op); found != holdNext.end() && found->second) { --found->second; held_.push_back({promise, std::move(result)}); }
    else promise->set_value(std::move(result));
    return future;
  }
  size_t held() { std::lock_guard lock(mutex_); return held_.size(); }
  void release() { std::lock_guard lock(mutex_); for (auto& [promise, result] : held_) promise->set_value(std::move(result)); held_.clear(); }
 private:
  Mem& pc_; std::mutex mutex_; std::vector<std::pair<std::shared_ptr<std::promise<Result>>, Result>> held_;
};
// Listing and lookup caches: a folder view needs no lookup per entry, a listing is reused within FileInfoTimeout, a
// write through the volume is seen at once, an answer older than a mutation is never cached, and nothing cached outlives a revocation.
void listingCaches() {
  {
    Mem mem; FakeFsp fsp; const auto api = fsp.api(); auto o = options(); o.fileInfoTimeoutMs = 300; fs::ShareFs share(api, mem, o); std::wstring l; CHECK_EQ(share.mount(l), 0); Vol v(fsp);
    mem.page = 20; mem.dir("view"); for (int i = 0; i < 50; ++i) mem.file("view/f" + std::to_string(i) + ".txt", std::string(size_t(i + 1), 'x'));
    PVOID dir = nullptr; FSP_FSCTL_FILE_INFO info{}; bool ok = false;
    CHECK_EQ(v.open(L"\\view", &dir, &info), 0); const auto names = v.list(dir, &ok); CHECK(ok && names.size() == 52); v.close(dir);
    const size_t lists = mem.count(Op::list), stats = share.statCalls;
    for (int i = 0; i < 50; ++i) {
      const auto name = L"\\view\\f" + std::to_wstring(i) + L".txt"; UINT32 attr = 0; PVOID c = nullptr;
      CHECK_EQ(v.sec(name.c_str(), &attr), 0); CHECK_EQ(v.open(name.c_str(), &c, &info), 0); CHECK_EQ(info.FileSize, uint64_t(i + 1)); v.close(c);
    }
    CHECK_EQ(share.statCalls.load(), stats);                                                            // every lookup came from the listing
    CHECK_EQ(v.open(L"\\view", &dir, &info), 0); CHECK(v.list(dir, &ok).size() == 52 && ok); v.close(dir);
    CHECK_EQ(mem.count(Op::list), lists);                                                               // listed again at once: no request
    // A write through the volume: lookups and listings show the new size at once.
    PVOID c = nullptr; CHECK_EQ(v.open(L"\\view\\f0.txt", &c, &info), 0); FSP_FSCTL_FILE_INFO w{}; CHECK_EQ(v.write(c, "0123456789", 0, &w), 0); v.close(c);
    CHECK_EQ(v.open(L"\\view\\f0.txt", &c, &info), 0); CHECK_EQ(info.FileSize, 10u); v.close(c);
    CHECK_EQ(v.open(L"\\view", &dir, &info), 0); CHECK(v.list(dir, &ok).size() == 52 && ok); v.close(dir); CHECK(mem.count(Op::list) > lists);
    CHECK_EQ(v.open(L"\\view\\f0.txt", &c, &info), 0); CHECK_EQ(info.FileSize, 10u); v.close(c);         // the new listing carries the new size
    // A change on the PC is seen once the cached answers are older than FileInfoTimeout.
    mem.file("view/f1.txt", "changed on the PC"); Sleep(350);
    CHECK_EQ(v.open(L"\\view\\f1.txt", &c, &info), 0); CHECK_EQ(info.FileSize, 17u); v.close(c);
    // Revocation: nothing cached is served afterwards.
    CHECK_EQ(v.open(L"\\view", &dir, &info), 0); (void)v.list(dir, &ok);
    share.unmount(); UINT32 attr = 0; auto* file = static_cast<fs::ShareFs::File*>(dir); std::vector<uint8_t> buffer(4096); ULONG used = 0;
    CHECK_EQ(share.getSecurityByName(const_cast<PWSTR>(L"\\view\\f2.txt"), &attr, nullptr, nullptr), STATUS_NETWORK_NAME_DELETED);
    CHECK_EQ(share.readDirectory(file, nullptr, nullptr, buffer.data(), ULONG(buffer.size()), &used), STATUS_NETWORK_NAME_DELETED);
    share.close(file);
  }
  // A listing and a lookup answered before a write cleared the caches arrive after it: they are used, not cached.
  for (const Op op : {Op::list, Op::stat}) {
    Mem mem; Delayed link(mem); FakeFsp fsp; const auto api = fsp.api(); auto o = options(); o.fileInfoTimeoutMs = 60000; fs::ShareFs share(api, link, o); std::wstring l; CHECK_EQ(share.mount(l), 0); Vol v(fsp);
    mem.dir("d"); mem.file("d/a.txt", "1234"); PVOID dir = nullptr, c = nullptr; FSP_FSCTL_FILE_INFO info{};
    if (op == Op::list) CHECK_EQ(v.open(L"\\d", &dir, &info), 0);
    link.holdNext[op] = 1;
    std::thread early([&] { if (op == Op::list) { bool ok = false; (void)v.list(dir, &ok); } else { UINT32 attr = 0; (void)v.sec(L"\\d\\a.txt", &attr); } });
    CHECK(eventually([&] { return link.held() == 1; }));                                               // answered by the PC: a.txt has 4 bytes
    CHECK_EQ(v.open(L"\\d\\a.txt", &c, &info), 0); FSP_FSCTL_FILE_INFO w{}; CHECK_EQ(v.write(c, "123456789", 0, &w), 0); v.close(c);
    link.release(); early.join();
    UINT32 attr = 0; CHECK_EQ(v.sec(L"\\d\\a.txt", &attr), 0); CHECK_EQ(v.open(L"\\d\\a.txt", &c, &info), 0);
    CHECK_EQ(info.FileSize, 9u);                                                                       // not the 4 bytes of the late answer
    v.close(c); if (dir) v.close(dir); share.unmount();
  }
}

// Folders that are open: what the PC adds, renames and deletes in them is told to Windows, what the desktop does itself is not, and
// nothing is asked while no folder is open.
void openFolders() {
  struct Rig {
    Mem mem; Delayed link{mem}; FakeFsp fsp; fs::Api api = fsp.api(); std::unique_ptr<fs::ShareFs> share; std::unique_ptr<Vol> v; FSP_FSCTL_FILE_INFO info{};
    explicit Rig(int every = 20, bool slow = false, bool notifies = true) {
      if (notifies) fsp.notifies(api);
      mem.folderTimes = true; mem.page = 256; auto o = options(); o.lookEvery = std::chrono::milliseconds(every); o.fileInfoTimeoutMs = 60000;
      share = std::make_unique<fs::ShareFs>(api, slow ? static_cast<Backend&>(mem) : link, o); std::wstring letter; CHECK_EQ(share->mount(letter), 0); v = std::make_unique<Vol>(fsp);
      mem.dir("Docs"); mem.file("Docs/a.txt", "1"); mem.file("Docs/b.txt", "2");
    }
    PVOID folder(const wchar_t* name, bool lists = true) { v->access = FILE_LIST_DIRECTORY; PVOID c = nullptr; CHECK_EQ(v->open(name, &c, &info), 0); v->access = 0; if (lists) (void)list(c); return c; }
    std::vector<std::wstring> list(PVOID c) { bool ok = false; auto names = v->list(c, &ok); CHECK(ok); return names; }
    void shut(PVOID c, const wchar_t* name, ULONG flags = 0) { v->cleanup(c, name, flags); v->close(c); }
    size_t looks(Op op = Op::stat, const char* path = nullptr) { std::lock_guard lock(mem.mutex); size_t n = 0; for (const auto& c : mem.calls) n += c.look && c.op == op && (!path || c.path == path); return n; }
    bool later(size_t rounds = 10) { const auto from = looks(); return eventually([&] { return looks() >= from + rounds; }); }
    bool hears(const std::string& what) { std::string all; (void)eventually([&] { all += fsp.heard(); return all.size() >= what.size(); }); if (all != what) std::cerr << "heard \"" << all << "\"\n"; return all == what; }
    bool silent(size_t rounds = 10) { return later(rounds) && hears(""); }
  };
  // The PC's changes, by the names Windows knows: a folder keeps the PC's letters, whatever the program used.
  {
    Rig r; const auto window = r.folder(L"\\DOCS"); const auto lists = r.looks(Op::list); CHECK(r.silent() && r.looks(Op::list) == lists);  // its time stands still: it is not listed
    r.mem.file("Docs/New.txt", "3"); CHECK(r.hears("+f \\Docs\\New.txt;")); CHECK(r.silent() && r.looks(Op::list) == lists + 2);  // listed once more after news, then not again
    r.mem.gone("Docs/New.txt"); CHECK(r.hears("-f \\Docs\\New.txt;"));
    r.mem.renamed("Docs/a.txt", "Docs/c.txt"); CHECK(r.hears("-f \\Docs\\a.txt;+f \\Docs\\c.txt;"));
    r.mem.dir("Docs/Sub"); CHECK(r.hears("+d \\Docs\\Sub;"));
    r.mem.renamed("Docs/b.txt", "Docs/B.TXT"); CHECK(r.hears("-f \\Docs\\b.txt;+f \\Docs\\B.TXT;"));      // only the letters, and in this order
    { std::lock_guard lock(r.mem.mutex); r.mem.nodes.erase("docs/c.txt"); } r.mem.dir("Docs/c.txt"); CHECK(r.hears("-f \\Docs\\c.txt;+d \\Docs\\c.txt;")); CHECK(r.silent());
    // Saved in place: the folder's time does not move, so it is told with the next name that comes or goes. A folder's time says nothing.
    { std::lock_guard lock(r.mem.mutex); auto& file = r.mem.nodes["docs/b.txt"]; file.size += 5; file.modified += 5; r.mem.nodes["docs/sub"].modified += 5; } CHECK(r.silent());
    { std::lock_guard lock(r.mem.mutex); r.mem.nodes["docs/sub"].marks = FILE_ATTRIBUTE_HIDDEN; } r.mem.file("Docs/z.txt", "");
    CHECK(r.hears("*st \\Docs\\B.TXT;*a \\Docs\\Sub;+f \\Docs\\z.txt;")); CHECK(r.silent());
    CHECK(r.fsp.begins == r.fsp.ends && !r.fsp.misused); r.shut(window, L"\\Docs");
  }
  // The desktop's own changes move the folder's time as well. They are no news, and the PC's between them are.
  {
    Rig r; const auto window = r.folder(L"\\Docs"); PVOID c = nullptr, d = nullptr; const auto lists = r.looks(Op::list);
    CHECK_EQ(r.v->create(L"\\Docs\\own.txt", false, &c, &r.info), 0); CHECK_EQ(r.v->write(c, "123", 0, &r.info), 0);
    CHECK(r.silent(20) && r.looks(Op::list) > lists);
    CHECK_EQ(r.v->write(c, "123456", 0, &r.info), 0); CHECK_EQ(r.v->t->SetBasicInfo(r.fsp.fs, c, FILE_ATTRIBUTE_HIDDEN, 0, 0, fs::toFileTime(1700000000000), 0, &r.info), 0);
    r.mem.file("Docs/pc.txt", ""); CHECK(r.hears("+f \\Docs\\pc.txt;")); CHECK(r.silent());                 // and nothing about what was written here
    { std::lock_guard lock(r.mem.mutex); r.mem.nodes["docs/own.txt"].modified += 5; } r.mem.file("Docs/pc2.txt", ""); CHECK(r.hears("*t \\Docs\\own.txt;+f \\Docs\\pc2.txt;"));  // the PC wrote to it later
    CHECK_EQ(r.v->t->Rename(r.fsp.fs, c, const_cast<PWSTR>(L"\\Docs\\own.txt"), const_cast<PWSTR>(L"\\Docs\\Own.txt"), FALSE), 0); CHECK(r.silent(20));
    CHECK_EQ(r.v->t->Rename(r.fsp.fs, c, const_cast<PWSTR>(L"\\Docs\\Own.txt"), const_cast<PWSTR>(L"\\Docs\\a.txt"), TRUE), 0); CHECK(r.silent(20));
    r.shut(c, L"\\Docs\\a.txt", FspCleanupDelete); CHECK(!r.mem.exists("Docs/a.txt")); CHECK(r.silent(20));
    CHECK_EQ(r.v->create(L"\\Docs\\Sub", true, &c, &r.info), 0); r.shut(c, L"\\Docs\\Sub"); CHECK(r.silent(20));
    r.mem.gone("Docs/b.txt"); r.mem.gone("Docs/Sub"); CHECK(r.hears("-f \\Docs\\b.txt;-d \\Docs\\Sub;"));  // what the PC does with them later is
    // The PC refuses a deletion, and Windows believes in it: the file comes back by itself. It refuses a new file, and makes it itself later.
    r.mem.held.insert("docs/pc.txt"); CHECK_EQ(r.v->open(L"\\Docs\\pc.txt", &c, &r.info), 0); r.shut(c, L"\\Docs\\pc.txt", FspCleanupDelete); CHECK(r.hears("+f \\Docs\\pc.txt;"));
    { std::lock_guard lock(r.mem.mutex); r.mem.fail["create"] = "drive_denied"; } CHECK_EQ(r.v->create(L"\\Docs\\not.txt", false, &d, &r.info), STATUS_ACCESS_DENIED); r.mem.file("Docs/not.txt", ""); CHECK(r.hears("+f \\Docs\\not.txt;"));
    CHECK(r.silent() && !r.fsp.misused); r.shut(window, L"\\Docs");
  }
  // They cross a listing: one that is from before them, and one from after them whose own answer is still on its way.
  {
    Rig r; const auto window = r.folder(L"\\Docs"); PVOID c = nullptr, d = nullptr; r.link.holding(Op::list); r.mem.file("Docs/pc.txt", ""); CHECK(eventually([&] { return r.link.held() == 1; }));
    CHECK_EQ(r.v->create(L"\\Docs\\own.txt", false, &c, &r.info), 0); CHECK_EQ(r.v->open(L"\\Docs\\a.txt", &d, &r.info), 0); r.shut(d, L"\\Docs\\a.txt", FspCleanupDelete);
    CHECK_EQ(r.v->open(L"\\Docs\\b.txt", &d, &r.info), 0); CHECK_EQ(r.v->write(d, "own words", 0, &r.info), 0); r.shut(d, L"\\Docs\\b.txt"); r.link.release();
    CHECK(r.hears("+f \\Docs\\pc.txt;")); CHECK(r.silent(20)); r.shut(c, L"\\Docs\\own.txt");
    r.link.holding(Op::create); NTSTATUS made = -1; PVOID m = nullptr;
    std::thread making([&] { FSP_FSCTL_OPEN_FILE_INFO all{}; made = r.v->t->Create(r.fsp.fs, const_cast<PWSTR>(L"\\Docs\\slow.txt"), 0, 0, 0, nullptr, 0, &m, &all.FileInfo); });
    CHECK(eventually([&] { return r.link.held() == 1; })); const auto lists = r.looks(Op::list); CHECK(eventually([&] { return r.looks(Op::list) > lists; })); CHECK(r.silent()); r.link.release(); making.join(); CHECK_EQ(made, 0); CHECK(r.silent(20));
    // A deletion that no program waits for: the folder is listed when it is over.
    CHECK_EQ(r.v->t->SetDelete(r.fsp.fs, m, const_cast<PWSTR>(L"\\Docs\\slow.txt"), TRUE), 0); r.link.holding(Op::remove); r.shut(m, L"\\Docs\\slow.txt", FspCleanupDelete);
    const auto before = r.looks(Op::list); CHECK(r.silent(20) && r.looks(Op::list) == before); r.link.release(); CHECK(r.silent(20) && r.looks(Op::list) > before);
    CHECK(!r.fsp.misused); r.shut(window, L"\\Docs");
  }
  // Between two pages of a look the desktop deletes a file, and so does the PC. The PC's list moves up: two files that are still there are in
  // neither page. Nothing is said of them, and what the PC deleted is told by the next listing.
  {
    Rig r; r.mem.page = 2; r.mem.file("Docs/c.txt", "3"); r.mem.file("Docs/d.txt", "4"); std::atomic<bool> between{false}; std::atomic<int> opened{-1};
    r.link.before = [&](const Call& c) {
      if (!c.look || c.op != Op::list || c.cursor != 2 || !between.exchange(false)) return;
      PVOID a = nullptr; FSP_FSCTL_FILE_INFO info{}; opened = r.v->open(L"\\Docs\\a.txt", &a, &info); if (!opened) r.shut(a, L"\\Docs\\a.txt", FspCleanupDelete);
      r.mem.gone("Docs/b.txt"); };
    const auto window = r.folder(L"\\Docs"); CHECK(r.silent()); between = true; r.mem.file("Docs/pc.txt", "");
    CHECK(r.hears("+f \\Docs\\pc.txt;-f \\Docs\\b.txt;")); CHECK_EQ(opened.load(), 0); CHECK(r.silent(20) && !r.mem.exists("Docs/a.txt")); r.shut(window, L"\\Docs");
  }
  // While the desktop fills the folder, one look in six lists it.
  {
    Rig r; std::atomic<bool> fills{false}; std::atomic<int> made{0}, refused{0};
    r.link.before = [&](const Call& c) {
      if (!fills || !c.look || c.op != Op::stat) return;
      PVOID m = nullptr; FSP_FSCTL_OPEN_FILE_INFO all{}; const auto name = L"\\Docs\\f" + std::to_wstring(made);
      if (r.v->t->Create(r.fsp.fs, const_cast<PWSTR>(name.c_str()), 0, 0, 0, nullptr, 0, &m, &all.FileInfo)) ++refused; else r.v->close(m);
      if (++made == 24) fills = false; };
    const auto window = r.folder(L"\\Docs"); CHECK(r.silent()); const auto lists = r.looks(Op::list); fills = true; CHECK(eventually([&] { return !fills; })); CHECK(r.silent());
    CHECK_EQ(r.looks(Op::list) - lists, 4u); CHECK_EQ(refused.load(), 0); r.shut(window, L"\\Docs");
  }
  // Nothing is asked without an open folder, nor for one that a program only asks about. A closed one is forgotten.
  {
    Rig r; PVOID c = nullptr, d = nullptr; CHECK_EQ(r.v->open(L"\\Docs", &c, &r.info), 0); CHECK_EQ(r.v->open(L"\\Docs\\a.txt", &d, &r.info), 0); Sleep(200); CHECK(r.looks() == 0); r.v->close(c); r.v->close(d);
    const auto window = r.folder(L"\\Docs"); CHECK(r.silent()); r.shut(window, L"\\Docs"); Sleep(200); const auto calls = r.looks(); r.mem.file("Docs/late.txt", ""); Sleep(200); CHECK(r.looks() == calls && r.hears(""));
    // Opened again: what came meanwhile is in its listing, and no news.
    r.share->setReadOnly(false); const auto again = r.folder(L"\\Docs"); CHECK(r.silent()); r.mem.gone("Docs/late.txt"); CHECK(r.hears("-f \\Docs\\late.txt;")); r.shut(again, L"\\Docs");
  }
  // A window lists with one handle and watches with another one, and a second window lists before the first has heard: both hear.
  {
    Rig r(150); r.shut(r.folder(L"\\Docs"), L"\\Docs"); r.mem.file("Docs/one.txt", ""); const auto watch = r.folder(L"\\Docs", false); CHECK(r.hears("+f \\Docs\\one.txt;"));
    r.mem.file("Docs/two.txt", ""); r.share->setReadOnly(false); const auto second = r.folder(L"\\docs"); CHECK(r.hears("+f \\Docs\\two.txt;")); r.shut(watch, L"\\Docs"); r.shut(second, L"\\Docs");
  }
  // A phone has two names that differ in their letters only, and lists them in any order: that is no news.
  {
    Rig r; std::atomic<int> turn{0}; r.link.after = [&](const Call& c, Result& answer) { if (c.op != Op::list || answer.entries.empty()) return; Entry twin = answer.entries.back(); twin.name = "B.TXT"; answer.entries.insert(turn++ % 2 ? answer.entries.begin() : answer.entries.end(), twin); };
    const auto window = r.folder(L"\\Docs"); CHECK(r.silent()); r.mem.file("Docs/0.txt", ""); CHECK(r.hears("+f \\Docs\\0.txt;")); CHECK(r.silent()); r.mem.gone("Docs/0.txt"); CHECK(r.hears("-f \\Docs\\0.txt;")); CHECK(r.silent() && turn >= 5); r.shut(window, L"\\Docs");
  }
  // Closed, or renamed from here, while it is looked at.
  {
    Rig r; const auto window = r.folder(L"\\Docs"); r.link.holding(Op::list); r.mem.file("Docs/pc.txt", ""); CHECK(eventually([&] { return r.link.held() == 1; })); r.shut(window, L"\\Docs"); r.link.release(); Sleep(200); CHECK(r.hears("")); }
  {
    Rig r; const auto window = r.folder(L"\\Docs"); r.link.holding(Op::list); r.mem.file("Docs/pc.txt", ""); CHECK(eventually([&] { return r.link.held() == 1; }));
    CHECK_EQ(r.v->t->Rename(r.fsp.fs, window, const_cast<PWSTR>(L"\\Docs"), const_cast<PWSTR>(L"\\Papers"), FALSE), 0); r.link.release();
    CHECK(r.hears("+f \\Papers\\pc.txt;")); CHECK(r.silent()); r.shut(window, L"\\Papers");
  }
  // Never between two pages that a program reads, and a program waits for the pages of a look: a list has no gaps then.
  {
    Rig r; r.mem.page = 1; const auto window = r.folder(L"\\Docs"); r.share->setReadOnly(false); r.link.holding(Op::list); std::vector<std::wstring> names;
    std::thread reads([&] { names = r.v->list(window); }); CHECK(eventually([&] { return r.link.held() == 1; })); r.mem.file("Docs/0.txt", ""); const auto lists = r.looks(Op::list); CHECK(r.silent() && r.looks(Op::list) == lists);
    r.link.release(); reads.join(); CHECK(r.hears("+f \\Docs\\0.txt;")); CHECK(r.silent());
    r.share->setReadOnly(false); r.link.holding(Op::list); r.mem.file("Docs/1.txt", ""); CHECK(eventually([&] { return r.link.held() == 1; }));
    std::atomic<bool> done{false}; std::thread waits([&] { names = r.v->list(window); done = true; }); Sleep(100); CHECK(!done); r.link.release(); waits.join(); CHECK(names.size() == 6); CHECK(r.hears("+f \\Docs\\1.txt;")); r.shut(window, L"\\Docs");
  }
  // The answer "not there" that is remembered here goes before Windows hears of the name.
  {
    Rig r; const auto window = r.folder(L"\\Docs"); UINT32 attributes = 0; CHECK_EQ(r.v->sec(L"\\Docs\\soon.txt", &attributes), STATUS_OBJECT_NAME_NOT_FOUND); CHECK_EQ(r.v->sec(L"\\Docs\\soon.txt", &attributes), STATUS_OBJECT_NAME_NOT_FOUND);
    const auto asked = r.share->statCalls.load(); r.mem.file("Docs/soon.txt", ""); CHECK(r.hears("+f \\Docs\\soon.txt;")); CHECK_EQ(r.v->sec(L"\\Docs\\soon.txt", &attributes), 0); CHECK(r.share->statCalls == asked); r.shut(window, L"\\Docs");
  }
  // A rename of the desktop is on its way: nothing is told then, and all of it afterwards. The drive's top is a folder like any other.
  {
    Rig r; const auto window = r.folder(L"\\"); { std::lock_guard lock(r.fsp.mutex); r.fsp.beginStatus = STATUS_CANT_WAIT; } r.mem.file("top.txt", ""); CHECK(r.silent());
    { std::lock_guard lock(r.fsp.mutex); r.fsp.beginStatus = 0; } CHECK(r.hears("+f \\top.txt;")); CHECK(r.silent() && r.fsp.begins == r.fsp.ends && !r.fsp.misused); r.shut(window, L"\\");
  }
  // Many at once: several parts, and a name that only changes its letters stays in one.
  {
    Rig r; const auto name = [](const char* first, int i) { return std::string("Docs/") + first + "ome file with a longer name " + std::to_string(i); }; for (int i = 0; i < 1500; ++i) r.mem.file(name("s", i), "");
    const auto window = r.folder(L"\\Docs"); CHECK(r.silent());
    { std::lock_guard lock(r.mem.mutex); r.mem.folderTimes = false; } for (int i = 0; i < 1499; ++i) r.mem.renamed(name("s", i), name("S", i));
    { std::lock_guard lock(r.mem.mutex); r.mem.folderTimes = true; } r.mem.gone(name("s", 1499)); CHECK(eventually([&] { std::lock_guard lock(r.fsp.mutex); return r.fsp.ends == 1; }));
    { std::lock_guard lock(r.fsp.mutex); CHECK(r.fsp.told.size() == 2999 && r.fsp.parts > 3 && r.fsp.begins == 1 && !r.fsp.misused); std::map<std::string, int> gone; size_t pairs = 0;
      for (const auto& one : r.fsp.told) { const auto key = lowerKey(utf8(one.name)); if (one.action == FILE_ACTION_REMOVED) gone[key] = one.part; else pairs += gone.count(key) && gone[key] == one.part; } CHECK_EQ(pairs, 1499u); }
    r.shut(window, L"\\Docs");
  }
  // A folder of 20,000 names is not listed whole anywhere: it is left alone, whoever finds that out.
  {
    Rig r; r.mem.page = 10000; r.mem.dir("Big"); { std::lock_guard lock(r.mem.mutex); for (int i = 0; i < 20000; ++i) { Mem::Node n; n.name = std::to_string(i); r.mem.nodes["big/" + n.name] = n; } }
    const auto watch = r.folder(L"\\Big", false), other = r.folder(L"\\Docs"); CHECK(eventually([&] { return r.looks(Op::list, "Big") == 2; })); CHECK(r.later()); const auto asked = r.looks(Op::stat, "Big");
    const auto window = r.folder(L"\\Big"); r.mem.file("Big/a", ""); CHECK(r.silent() && r.looks(Op::stat, "Big") == asked && r.looks(Op::list, "Big") == 2); r.shut(watch, L"\\Big"); r.shut(window, L"\\Big"); r.shut(other, L"\\Docs");
  }
  // The eight newest are looked at. An older one catches up when its turn comes.
  {
    Rig r; std::vector<PVOID> windows; for (int i = 0; i < 9; ++i) { r.mem.dir("d" + std::to_string(i)); windows.push_back(r.folder((L"\\d" + std::to_wstring(i)).c_str())); }
    CHECK(r.later(40)); const auto oldest = r.looks(Op::stat, "d0"), newest = r.looks(Op::stat, "d8"); r.mem.file("d0/x", ""); CHECK(r.silent(40)); CHECK(r.looks(Op::stat, "d0") == oldest && r.looks(Op::stat, "d8") > newest);
    r.shut(windows[8], L"\\d8"); CHECK(r.hears("+f \\d0\\x;")); for (int i = 0; i < 8; ++i) r.shut(windows[size_t(i)], L"");
  }
  // A slow PC: one question at a time for all folders, and a pause that grows with the answers.
  {
    Rig r(10, true); r.mem.dir("Two"); r.mem.dir("Three"); r.mem.delay = std::chrono::milliseconds(50); const PVOID windows[]{r.folder(L"\\Docs"), r.folder(L"\\Two"), r.folder(L"\\Three")}; CHECK(r.later(3)); r.mem.peak = 0; const auto from = r.looks(); Sleep(2000);
    const auto asked = r.looks() - from; CHECK(r.mem.peak == 1 && asked >= 3 && asked <= 12); r.mem.file("Docs/slow.txt", ""); CHECK(r.hears("+f \\Docs\\slow.txt;")); for (const auto c : windows) r.shut(c, L"");
  }
  // A PC that fails: nothing is told. Without a channel the round is over at the first answer; what is refused for one folder is asked again much later.
  {
    Rig r(5); r.mem.dir("Two"); const auto old = r.folder(L"\\Docs"), window = r.folder(L"\\Two"); const auto fails = [&](const char* op, const char* code) { std::lock_guard lock(r.mem.mutex); r.mem.fail.clear(); if (*op) r.mem.fail[op] = code; };
    fails("stat", "drive_unavailable"); CHECK(r.later(3)); const auto first = r.looks(Op::stat, "Docs"); CHECK(r.later() && r.looks(Op::stat, "Docs") == first);
    r.mem.file("Docs/x.txt", ""); r.mem.gone("Docs/a.txt"); CHECK(r.silent()); const auto lists = r.looks(Op::list); fails("list", "drive_io_failed"); CHECK(eventually([&] { return r.looks(Op::list) > lists; }));
    const auto failed = r.looks(Op::stat, "Docs"), others = r.looks(Op::stat, "Two"); CHECK(eventually([&] { return r.looks(Op::stat, "Two") >= others + 10; })); CHECK(r.looks(Op::stat, "Docs") == failed && r.hears(""));
    fails("", ""); CHECK(r.hears("-f \\Docs\\a.txt;+f \\Docs\\x.txt;")); r.shut(old, L""); r.shut(window, L"");
  }
  // The drive is taken away while the PC does not answer a look, and while Windows has no room for the end of the notices: at once, and
  // nothing is told afterwards.
  {
    Rig r(5, true); const auto window = r.folder(L"\\Docs"); r.mem.hold = true; CHECK(eventually([&] { return r.mem.inflight == 1; })); const auto at = GetTickCount64(); r.share->unmount(); CHECK(GetTickCount64() - at < 1000);
    const auto log = r.fsp.log(); CHECK(log.size() == 6 && log[3] == "unmount" && log[4] == "stop" && log[5] == "delete"); r.mem.hold = false; Sleep(50); CHECK(r.fsp.begins == 0 && !r.fsp.misused); r.share->close(static_cast<fs::ShareFs::File*>(window));
  }
  {
    Rig r(5); const auto window = r.folder(L"\\Docs"); { std::lock_guard lock(r.fsp.mutex); r.fsp.endStatus = STATUS_INSUFFICIENT_RESOURCES; } r.mem.file("Docs/x.txt", ""); CHECK(r.hears("+f \\Docs\\x.txt;")); Sleep(50); CHECK(r.fsp.ends == 0);
    const auto at = GetTickCount64(); r.share->unmount(); CHECK(GetTickCount64() - at < 1000 && !r.fsp.misused); r.share->close(static_cast<fs::ShareFs::File*>(window));
  }
  // A WinFsp without these functions: the drive works as it always did.
  { Rig r(5, false, false); const auto window = r.folder(L"\\Docs"); r.mem.file("Docs/x.txt", ""); Sleep(100); CHECK(r.looks() == 0 && r.fsp.told.empty()); r.shut(window, L"\\Docs"); }
}
void openDescriptorsStayCurrent() {
  Mem mem; FakeFsp fsp; const auto api = fsp.api(); auto o = options(); o.fileInfoTimeoutMs = 10;
  fs::ShareFs share(api, mem, o); std::wstring letter; CHECK_EQ(share.mount(letter), 0); Vol v(fsp);
  CHECK(fsp.params.UmFileContextIsUserContext2);
  mem.file("live.txt", "old data"); PVOID a = nullptr, b = nullptr; FSP_FSCTL_FILE_INFO info{}; std::string text;
  CHECK_EQ(v.open(L"\\live.txt", &a, &info), 0); CHECK_EQ(v.open(L"\\LIVE.txt", &b, &info), 0); CHECK(a != b);
  CHECK_EQ(v.read(a, text, 0, 8), 0); CHECK(text == "old data");
  CHECK_EQ(v.read(b, text, 0, 8), 0); CHECK(text == "old data");
  mem.file("live.txt", "new data"); { std::lock_guard lock(mem.mutex); mem.nodes["live.txt"].modified += 2000; }
  Sleep(20); CHECK_EQ(v.t->GetFileInfo(fsp.fs, a, &info), 0);
  CHECK_EQ(v.read(a, text, 0, 8), 0); CHECK(text == "new data");
  CHECK_EQ(v.read(b, text, 0, 8), 0); CHECK(text == "new data");  // refresh on read even without GetFileInfo
  mem.file("live.txt", "x"); { std::lock_guard lock(mem.mutex); mem.nodes["live.txt"].modified += 3000; }
  Sleep(20); CHECK_EQ(v.read(a, text, 1, 8), STATUS_END_OF_FILE); CHECK(text.empty());
  v.close(a); v.close(b);
  // Appends through two descriptors use the current PC size, not each Open's size.
  mem.file("append.txt", ""); CHECK_EQ(v.open(L"\\append.txt", &a, &info), 0); CHECK_EQ(v.open(L"\\append.txt", &b, &info), 0);
  CHECK_EQ(v.write(a, "one", 0, &info, true), 0); CHECK_EQ(v.write(b, "two", 0, &info, true), 0); CHECK(mem.content("append.txt") == "onetwo");
  CHECK_EQ(v.read(a, text, 3, 3), 0); CHECK(text == "two");
  v.close(a); v.close(b);
}

void openDescendantsFollowRename() {
  Mem mem; FakeFsp fsp; const auto api = fsp.api(); fs::ShareFs share(api, mem, options()); std::wstring letter; CHECK_EQ(share.mount(letter), 0); Vol v(fsp);
  mem.dir("docs"); mem.dir("docs/sub"); mem.file("docs/sub/a.txt", "hello");
  PVOID dir = nullptr, a = nullptr, b = nullptr; FSP_FSCTL_FILE_INFO info{}; std::string text;
  CHECK_EQ(v.open(L"\\docs", &dir, &info), 0); CHECK_EQ(v.open(L"\\docs\\sub\\a.txt", &a, &info), 0); CHECK_EQ(v.open(L"\\DOCS\\sub\\a.txt", &b, &info), 0);
  CHECK_EQ(v.read(a, text, 0, 8), 0);
  CHECK_EQ(v.t->Rename(fsp.fs, dir, const_cast<PWSTR>(L"\\docs"), const_cast<PWSTR>(L"\\Moved"), FALSE), 0);
  CHECK_EQ(v.read(a, text, 0, 8), 0); CHECK(text == "hello");
  CHECK_EQ(v.write(b, "H", 0, &info), 0); CHECK(mem.content("Moved/sub/a.txt") == "Hello");
  CHECK_EQ(v.t->Rename(fsp.fs, dir, const_cast<PWSTR>(L"\\Moved"), const_cast<PWSTR>(L"\\moved"), FALSE), 0);
  CHECK_EQ(v.read(b, text, 0, 8), 0); CHECK(text == "Hello");
  v.close(a); v.close(b); v.close(dir);
  // Replaced destination descriptors fail honestly; they cannot write/delete the new object.
  mem.file("old.txt", "old"); mem.file("temp.txt", "new");
  CHECK_EQ(v.open(L"\\old.txt", &a, &info), 0); CHECK_EQ(v.open(L"\\temp.txt", &b, &info), 0);
  CHECK_EQ(v.t->Rename(fsp.fs, b, const_cast<PWSTR>(L"\\temp.txt"), const_cast<PWSTR>(L"\\old.txt"), TRUE), 0);
  CHECK_EQ(v.read(a, text, 0, 8), STATUS_FILE_DELETED); CHECK_EQ(v.write(a, "bad", 0, &info), STATUS_FILE_DELETED);
  v.cleanup(a, L"\\old.txt", FspCleanupDelete); CHECK(mem.content("old.txt") == "new");
  CHECK_EQ(v.read(b, text, 0, 8), 0); CHECK(text == "new"); v.close(a); v.close(b);
}

void boundsAndVolumeFlush() {
  Mem mem; FakeFsp fsp; const auto api = fsp.api(); fs::ShareFs share(api, mem, options()); std::wstring letter; CHECK_EQ(share.mount(letter), 0); Vol v(fsp);
  mem.file("bounded.txt", "safe"); PVOID file = nullptr; FSP_FSCTL_FILE_INFO info{};
  CHECK_EQ(v.open(L"\\bounded.txt", &file, &info), 0);
  const size_t before = mem.count(Op::write);
  CHECK_EQ(v.write(file, std::string(chunkBytes + 1, 'x'), UINT64_MAX - 3, &info), STATUS_INVALID_PARAMETER);
  CHECK_EQ(v.write(file, "x", wire::maxFileSize, &info), STATUS_INVALID_PARAMETER);
  CHECK_EQ(v.t->SetFileSize(fsp.fs, file, UINT64_MAX, TRUE, &info), STATUS_INVALID_PARAMETER);
  CHECK(mem.count(Op::write) == before && mem.content("bounded.txt") == "safe");
  Call bad; bad.op = Op::write; bad.share = "docs"; bad.path = "bounded.txt"; bad.offset = wire::maxFileSize; bad.data = {'x'};
  Call decoded; CHECK(!wire::callParse(wire::callFrame(1, bad), decoded));
  CHECK_EQ(v.write(file, "S", 0, &info), 0);
  mem.fail["flush"] = "drive_io_failed"; CHECK_EQ(v.t->Flush(fsp.fs, nullptr, &info), STATUS_UNEXPECTED_IO_ERROR);
  mem.fail.clear(); CHECK_EQ(v.t->Flush(fsp.fs, nullptr, &info), 0); CHECK_EQ(mem.flushes.load(), 1u);
  CHECK_EQ(v.t->Flush(fsp.fs, nullptr, &info), 0); CHECK_EQ(mem.flushes.load(), 1u);
  share.setReadOnly(true); const auto removes = mem.count(Op::remove); v.cleanup(file, L"\\bounded.txt", FspCleanupDelete);
  CHECK_EQ(mem.count(Op::remove), removes); CHECK(mem.exists("bounded.txt")); v.close(file);
}

// ---- pipes and processes without processes -----------------------------------------------
class Pipe {
 public:
  void write(const uint8_t* data, size_t size) { std::lock_guard lock(mutex_); if (closed_) return; bytes_.insert(bytes_.end(), data, data + size); changed_.notify_all(); }
  size_t read(uint8_t* out, size_t size) { std::unique_lock lock(mutex_); changed_.wait(lock, [&] { return closed_ || !bytes_.empty(); }); if (bytes_.empty()) return 0; const size_t n = std::min(size, bytes_.size()); for (size_t i = 0; i < n; ++i) { out[i] = bytes_.front(); bytes_.pop_front(); } return n; }
  void close() { { std::lock_guard lock(mutex_); closed_ = true; } changed_.notify_all(); }
 private:
  std::mutex mutex_; std::condition_variable changed_; std::deque<uint8_t> bytes_; bool closed_ = false;
};
struct Link2 { Pipe toHelper, toService; };

void bridgeAndHelper() {
  Mem pc; FakeFsp fsp; auto api = fsp.api(); fsp.notifies(api); pc.folderTimes = true; Link2 link; std::atomic<bool> lost{false};
  fs::Helper helper(api, {[&](uint8_t* b, size_t n) { return link.toHelper.read(b, n); }, [&](const std::vector<uint8_t>& bytes) { link.toService.write(bytes.data(), bytes.size()); return true; }}, currentSid());
  std::atomic<int> code{-1}; std::thread helperThread([&] { code = helper.run(); });
  fs::FsBridge bridge(pc, [&](uint8_t* b, size_t n) { return link.toService.read(b, n); }, [&](const std::vector<uint8_t>& bytes) { link.toHelper.write(bytes.data(), bytes.size()); return true; }, [&] { link.toHelper.close(); }, [&] { lost = true; });
  CHECK(bridge.waitReady(std::chrono::seconds(5)).empty());
  pc.dir("docs"); pc.file("docs/a.txt", "from the pc");
  const std::string token = std::string(sharePrefix) + randomToken();
  auto mounted = bridge.mount({token, "docs", "Documents (\xEB\x82\xB4 PC)", false}, std::chrono::seconds(5));
  CHECK(mounted.letter == "Z" && mounted.error.empty());
  CHECK(helper.mounted() == 1);
  Vol v(fsp);
  // A read inside the VM goes helper -> service -> relay (the PC) and back.
  PVOID ctx = nullptr; FSP_FSCTL_FILE_INFO info{}; std::string text;
  CHECK_EQ(v.open(L"\\docs\\a.txt", &ctx, &info), 0); CHECK_EQ(v.read(ctx, text, 0, 64), 0); CHECK(text == "from the pc");
  CHECK_EQ(v.write(ctx, "X", 0, &info), 0); CHECK(pc.content("docs/a.txt") == "Xrom the pc"); CHECK_EQ(v.t->Flush(fsp.fs, ctx, &info), 0); v.cleanup(ctx, L"\\docs\\a.txt", 0); CHECK_EQ(pc.flushes.load(), 1u); v.close(ctx);
  CHECK(bridge.served() >= 4);                                                                          // stat, read, write, flush
  // A folder that is open: what the PC adds is told within 3 s, at the pace of a real drive, and the service knows a look from a program's question.
  v.access = FILE_LIST_DIRECTORY; CHECK_EQ(v.open(L"\\docs", &ctx, &info), 0); v.access = 0; bool ok = false; CHECK(v.list(ctx, &ok).size() == 3 && ok); pc.file("docs/b.txt", ""); const auto added = GetTickCount64();
  CHECK(eventually([&] { std::lock_guard lock(fsp.mutex); return fsp.told.size() == 1; }) && GetTickCount64() - added < 3000 && fsp.heard() == "+f \\docs\\b.txt;");
  { std::lock_guard lock(pc.mutex); size_t looks = 0, others = 0; for (const auto& c : pc.calls) if (c.path == "docs") ++(c.look ? looks : others); CHECK(looks >= 2 && others >= 2); } v.cleanup(ctx, L"\\docs", 0); v.close(ctx);
  const auto countOf = [&](const char* name) { const auto log = fsp.log(); return std::count(log.begin(), log.end(), std::string(name)); };
  // A second share with a failing mount (no letter) is reported and forgotten.
  fsp.mountStatus = STATUS_NO_SUCH_DEVICE;
  auto failed = bridge.mount({std::string(sharePrefix) + randomToken(), "pics", "Pictures", false}, std::chrono::seconds(5)); CHECK(failed.letter.empty() && failed.error == "drive_letter_unavailable" && failed.status == STATUS_NO_SUCH_DEVICE);
  fsp.mountStatus = STATUS_ACCESS_DENIED;
  auto denied = bridge.mount({std::string(sharePrefix) + randomToken(), "pics", "Pictures", false}, std::chrono::seconds(5)); CHECK(denied.error == "drive_map_failed");
  fsp.mountStatus = 0; CHECK(helper.mounted() == 1);
  // read-only changes reach the live volume.
  bridge.setReadOnly(token, true); CHECK(eventually([&] { PVOID c = nullptr; FSP_FSCTL_FILE_INFO i{}; if (v.open(L"\\docs\\a.txt", &c, &i)) return false; const NTSTATUS s = v.write(c, "Z", 0, &i); v.close(c); return s == STATUS_MEDIA_WRITE_PROTECTED; }));
  bridge.setReadOnly(token, false);
  // Unmounting ends access first.
  const auto unmountsBefore = countOf("unmount"), deletesBefore = countOf("delete");
  CHECK(bridge.unmount(token, std::chrono::seconds(5))); CHECK(helper.mounted() == 0);
  CHECK(countOf("unmount") == unmountsBefore + 1 && countOf("delete") == deletesBefore + 1);
  // The helper's calls for a share the service does not know are refused by the bridge.
  Call stranger; stranger.op = Op::stat; stranger.share = "other"; stranger.path = "";
  const auto frame = wire::encode(wire::callFrame(900, stranger)); link.toService.write(frame.data(), frame.size());
  // (no helper-side share named "other" exists; the reply is a result frame the helper drops - the bridge must stay up)
  CHECK(bridge.alive());
  bridge.signalStop(); helperThread.join(); CHECK_EQ(code.load(), 0);
  link.toService.close(); bridge.stop();                                                                // the helper ended: its output pipe closes
  CHECK(!lost);                                                                                         // a requested stop is not a loss
}

void concurrentAppendsKeepBothWrites() {
  Mem pc; pc.file("append.txt", ""); pc.file("read.txt", "readable"); pc.file("write.txt", "old");
  class HeldFirstWrite final : public Backend {
   public:
    explicit HeldFirstWrite(Mem& pc) : pc_(pc) {}
    std::promise<void> entered;
    std::future<Result> submit(Call call) override {
      if (call.op == Op::write && lowerKey(call.path) == "append.txt") {
        std::lock_guard lock(mutex_); offsets_.push_back(call.offset);
        if (!saved_) { saved_ = std::move(call); auto future = held_.get_future(); entered.set_value(); return future; }
      }
      return pc_.submit(std::move(call));
    }
    void release() {
      std::optional<Call> call;
      { std::lock_guard lock(mutex_); if (!saved_ || released_) return; released_ = true; call = saved_; }
      held_.set_value(pc_.submit(std::move(*call)).get());
    }
    std::vector<uint64_t> offsets() { std::lock_guard lock(mutex_); return offsets_; }
    ~HeldFirstWrite() override { release(); }
   private:
    Mem& pc_; std::mutex mutex_; std::optional<Call> saved_; std::promise<Result> held_; bool released_ = false;
    std::vector<uint64_t> offsets_;
  } backend(pc);
  FakeFsp fsp; const auto api = fsp.api(); fs::ShareFs share(api, backend, options()); std::wstring letter; CHECK_EQ(share.mount(letter), 0); Vol v(fsp);
  PVOID first = nullptr, second = nullptr, reader = nullptr, writer = nullptr; FSP_FSCTL_FILE_INFO info{};
  CHECK_EQ(v.open(L"\\append.txt", &first, &info), 0); CHECK_EQ(v.open(L"\\APPEND.TXT", &second, &info), 0);
  CHECK_EQ(v.open(L"\\read.txt", &reader, &info), 0); CHECK_EQ(v.open(L"\\write.txt", &writer, &info), 0);
  auto entered = backend.entered.get_future();
  auto firstWrite = std::async(std::launch::async, [&] { FSP_FSCTL_FILE_INFO i{}; ULONG done = 0; const auto status = v.write(first, "A", 0, &i, true, false, &done); return std::pair{status, done}; });
  CHECK(entered.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
  std::promise<void> secondStarted; auto started = secondStarted.get_future();
  auto secondWrite = std::async(std::launch::async, [&] { secondStarted.set_value(); FSP_FSCTL_FILE_INFO i{}; ULONG done = 0; const auto status = v.write(second, "B", 0, &i, true, false, &done); return std::pair{status, done}; });
  CHECK(started.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
  auto unrelatedRead = std::async(std::launch::async, [&] { std::string text; const auto status = v.read(reader, text, 0, 8); return std::pair{status, text}; });
  auto unrelatedWrite = std::async(std::launch::async, [&] { FSP_FSCTL_FILE_INFO i{}; return v.write(writer, "new", 0, &i); });
  const bool readReady = unrelatedRead.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
  const bool writeReady = unrelatedWrite.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
  // The backend retains A without changing the PC. Before the fix B reaches
  // the same old EOF and completes here, so releasing A overwrites B. With
  // per-file serialization B remains queued; unrelated files still complete.
  const bool secondBeforeRelease = secondWrite.wait_for(std::chrono::milliseconds(250)) == std::future_status::ready;
  backend.release();
  const auto a = firstWrite.get(), b = secondWrite.get(); const auto r = unrelatedRead.get(); const auto w = unrelatedWrite.get();
  const auto offsets = backend.offsets();
  CHECK_EQ(a.first, 0); CHECK_EQ(a.second, 1u); CHECK_EQ(b.first, 0); CHECK_EQ(b.second, 1u);
  CHECK(readReady && writeReady); CHECK_EQ(r.first, 0); CHECK(r.second == "readable"); CHECK_EQ(w, 0); CHECK(pc.content("write.txt") == "new");
  CHECK(!secondBeforeRelease); CHECK(pc.content("append.txt") == "AB"); CHECK(offsets == std::vector<uint64_t>({0, 1}));
  std::cout << "{\"kind\":\"two-handle-append-gated\",\"secondCompletedBeforeFirstRelease\":" << (secondBeforeRelease ? "true" : "false") << ",\"finalBytes\":" << pc.sizeOf("append.txt") << ",\"expectedBytes\":2,\"unrelatedReadCompleted\":" << (readReady ? "true" : "false") << ",\"unrelatedWriteCompleted\":" << (writeReady ? "true" : "false") << ",\"realMount\":false,\"pcExternalAppendAtomicityTested\":false}\n";
  v.close(first); v.close(second); v.close(reader); v.close(writer); share.unmount();
}

void mutationGateKeepsChunkWindowAndBoundsWait() {
  for (const bool queuedTimeout : {false, true}) {
    Mem pc; pc.file("window.bin", "");
    class Window final : public Backend {
     public:
      explicit Window(Mem& pc) : pc_(pc) {}
      std::promise<void> full; std::atomic<unsigned> writes{0};
      std::future<Result> submit(Call call) override {
        if (call.op == Op::write) {
          ++writes; std::lock_guard lock(mutex_);
          if (!released_) { auto promise = std::make_shared<std::promise<Result>>(); auto future = promise->get_future(); held_.emplace_back(std::move(call), promise); if (held_.size() == maxInFlight) full.set_value(); return future; }
        }
        return pc_.submit(std::move(call));
      }
      void release() {
        std::vector<std::pair<Call, std::shared_ptr<std::promise<Result>>>> held;
        { std::lock_guard lock(mutex_); released_ = true; held.swap(held_); }
        for (auto& [call, promise] : held) promise->set_value(pc_.submit(std::move(call)).get());
      }
      ~Window() override { release(); }
     private:
      Mem& pc_; std::mutex mutex_; bool released_ = false;
      std::vector<std::pair<Call, std::shared_ptr<std::promise<Result>>>> held_;
    } backend(pc);
    auto o = options(); o.callTimeout = std::chrono::milliseconds(queuedTimeout ? 500 : 3000);
    FakeFsp fsp; const auto api = fsp.api(); fs::ShareFs share(api, backend, o); std::wstring letter; CHECK_EQ(share.mount(letter), 0); Vol v(fsp);
    PVOID first = nullptr, second = nullptr; FSP_FSCTL_FILE_INFO info{}; CHECK_EQ(v.open(L"\\window.bin", &first, &info), 0); CHECK_EQ(v.open(L"\\WINDOW.BIN", &second, &info), 0);
    const std::string bytes(size_t(chunkBytes) * maxInFlight, 'X'); auto full = backend.full.get_future();
    auto writer = std::async(std::launch::async, [&] { FSP_FSCTL_FILE_INFO i{}; ULONG done = 0; const auto status = v.write(first, bytes, 0, &i, true, false, &done); return std::pair{status, done}; });
    CHECK(full.wait_for(std::chrono::seconds(2)) == std::future_status::ready); CHECK_EQ(backend.writes.load(), unsigned(maxInFlight));
    if (queuedTimeout) {
      const auto began = Clock::now();
      auto queued = std::async(std::launch::async, [&] { FSP_FSCTL_FILE_INFO i{}; ULONG done = 0; const auto status = v.write(second, "Y", 0, &i, true, false, &done); return std::pair{status, done}; });
      CHECK(queued.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
      const auto result = queued.get(); CHECK_EQ(result.first, STATUS_IO_TIMEOUT); CHECK_EQ(result.second, 0u);
      CHECK(Clock::now() - began < std::chrono::seconds(2)); CHECK_EQ(backend.writes.load(), unsigned(maxInFlight));
    }
    backend.release(); const auto result = writer.get();
    if (!queuedTimeout) { CHECK_EQ(result.first, 0); CHECK_EQ(result.second, ULONG(bytes.size())); CHECK(pc.content("window.bin") == bytes); }
    v.close(first); v.close(second); share.unmount();
  }
}

void flushDoesNotForgetConcurrentWrite() {
  Mem pc; pc.file("a.txt", "abc");
  struct FlushGate final : Backend {
    Mem& pc; std::atomic<bool> armed{true}; std::promise<void> entered; std::promise<Result> held; Call saved;
    explicit FlushGate(Mem& source) : pc(source) {}
    std::future<Result> submit(Call call) override {
      if (call.op == Op::flush && armed.exchange(false)) { saved = std::move(call); auto future = held.get_future(); entered.set_value(); return future; }
      return pc.submit(std::move(call));
    }
    void release() { held.set_value(pc.submit(saved).get()); }
  } backend(pc);
  FakeFsp fsp; const auto api = fsp.api(); fs::ShareFs share(api, backend, options()); std::wstring letter;
  CHECK_EQ(share.mount(letter), 0); Vol v(fsp); PVOID ctx = nullptr; FSP_FSCTL_FILE_INFO info{};
  CHECK_EQ(v.open(L"\\a.txt", &ctx, &info), 0); CHECK_EQ(v.write(ctx, "X", 0, &info), 0);
  auto entered = backend.entered.get_future();
  auto pending = std::async(std::launch::async, [&] { FSP_FSCTL_FILE_INFO flushed{}; return v.t->Flush(fsp.fs, ctx, &flushed); });
  CHECK(entered.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
  // The first flush is pending while a later write has already completed.
  CHECK_EQ(v.write(ctx, "Y", 1, &info), 0); backend.release(); CHECK_EQ(pending.get(), 0);
  CHECK_EQ(pc.flushes.load(), 1u); CHECK(pc.content("a.txt") == "XYc");
  // The later write is not marked as saved: a flush of the whole volume sends it once more.
  CHECK_EQ(v.t->Flush(fsp.fs, nullptr, &info), 0); CHECK_EQ(pc.flushes.load(), 2u);
  CHECK_EQ(v.t->Flush(fsp.fs, nullptr, &info), 0); CHECK_EQ(pc.flushes.load(), 2u);
  v.cleanup(ctx, L"\\a.txt", 0); v.close(ctx); share.unmount();
}

void lateMountIsCancelled() {
  Mem pc; Link2 link; FakeFsp fsp;
  std::mutex gate; std::condition_variable wake; bool entered = false, released = false;
  fsp.beforeMount = [&] { std::unique_lock lock(gate); entered = true; wake.notify_all(); wake.wait(lock, [&] { return released; }); };
  const auto api = fsp.api();
  fs::Helper helper(api, {[&](uint8_t* b, size_t n) { return link.toHelper.read(b, n); }, [&](const std::vector<uint8_t>& bytes) { link.toService.write(bytes.data(), bytes.size()); return true; }}, currentSid());
  std::atomic<int> code{-1}; std::thread helperThread([&] { code = helper.run(); });
  fs::FsBridge bridge(pc, [&](uint8_t* b, size_t n) { return link.toService.read(b, n); }, [&](const std::vector<uint8_t>& bytes) { link.toHelper.write(bytes.data(), bytes.size()); return true; }, [&] { link.toHelper.close(); });
  CHECK(bridge.waitReady(std::chrono::seconds(2)).empty());
  const std::string token = std::string(sharePrefix) + randomToken();
  auto pending = std::async(std::launch::async, [&] { return bridge.mount({token, "docs", "Documents", false}, std::chrono::milliseconds(100)); });
  { std::unique_lock lock(gate); CHECK(wake.wait_for(lock, std::chrono::seconds(2), [&] { return entered; })); }
  const auto result = pending.get(); CHECK(result.letter.empty() && result.error == "drive_map_failed");
  { std::lock_guard lock(gate); released = true; } wake.notify_all();
  // The mount really completes after its caller timed out. It must be removed
  // while the helper stays alive; helper shutdown must not hide an orphan.
  CHECK(eventually([&] { const auto events = fsp.log(); return std::count(events.begin(), events.end(), "unmount") == 1 && helper.mounted() == 0; }));
  CHECK(bridge.alive());
  const std::string replacement = std::string(sharePrefix) + randomToken();
  const auto next = bridge.mount({replacement, "docs", "Documents", false}, std::chrono::seconds(2));
  CHECK(next.error.empty() && next.letter == "Z" && helper.mounted() == 1);
  CHECK(bridge.unmount(replacement, std::chrono::seconds(2))); CHECK(helper.mounted() == 0);
  bridge.signalStop(); helperThread.join(); CHECK_EQ(code.load(), 0); link.toService.close(); bridge.stop();
}

void helperLossAndMissingWinFsp() {
  // The helper dies: the service learns, pending calls fail instead of hanging.
  { Mem pc; Link2 link; std::atomic<bool> lost{false};
    fs::FsBridge bridge(pc, [&](uint8_t* b, size_t n) { return link.toService.read(b, n); }, [&](const std::vector<uint8_t>& bytes) { link.toHelper.write(bytes.data(), bytes.size()); return true; }, [&] { link.toHelper.close(); }, [&] { lost = true; });
    const auto ready = wire::encode(wire::controlFrame("{\"type\":\"ready\"}")); link.toService.write(ready.data(), ready.size()); CHECK(bridge.waitReady(std::chrono::seconds(2)).empty());
    link.toService.close(); CHECK(eventually([&] { return !bridge.alive() && lost.load(); }));
    auto r = bridge.mount({std::string(sharePrefix) + randomToken(), "docs", "D", false}, std::chrono::milliseconds(300)); CHECK(r.letter.empty() && r.error == "drive_map_failed");
    bridge.stop(); }
  // WinFsp missing in the user session: the helper says so, the service reports a fixed error.
  { Mem pc; Link2 link; fs::Api none; std::atomic<int> code{-1};
    fs::Helper helper(none, {[&](uint8_t* b, size_t n) { return link.toHelper.read(b, n); }, [&](const std::vector<uint8_t>& bytes) { link.toService.write(bytes.data(), bytes.size()); return true; }}, currentSid());
    std::thread t([&] { code = helper.run(); });
    fs::FsBridge bridge(pc, [&](uint8_t* b, size_t n) { return link.toService.read(b, n); }, [&](const std::vector<uint8_t>& bytes) { link.toHelper.write(bytes.data(), bytes.size()); return true; }, [&] { link.toHelper.close(); });
    CHECK(bridge.waitReady(std::chrono::seconds(5)) == "winfsp_missing"); t.join(); CHECK_EQ(code.load(), 3); link.toService.close(); bridge.stop(); }
  // A service that stops answering: pending calls fail when the pipe closes.
  { Link2 link; fs::PipeBackend backend([&](const std::vector<uint8_t>& bytes) { link.toService.write(bytes.data(), bytes.size()); return true; });
    Call c; c.op = Op::stat; c.share = "docs"; auto f = backend.submit(c); CHECK(backend.pending() == 1); backend.close(); CHECK(f.get().error == "drive_unavailable"); auto g = backend.submit(c); CHECK(g.get().error == "drive_unavailable"); }
  { fs::PipeBackend backend([](const std::vector<uint8_t>&) { return false; }); Call c; c.op = Op::stat; c.share = "docs"; CHECK(backend.submit(c).get().error == "drive_unavailable" && backend.pending() == 0); }
}

struct SimulatedProcessState {
  Pipe output; std::atomic<bool> ended{false}; std::atomic<unsigned> terminated{0};
};
class SimulatedProcess final : public fs::UserProcess {
 public:
  explicit SimulatedProcess(std::shared_ptr<SimulatedProcessState> state, const std::string& mode) : state_(std::move(state)) {
    if (mode == "unavailable") reply("{\"type\":\"unavailable\",\"error\":\"winfsp_missing\"}");
    if (mode != "ready") closeInput(); else reply("{\"type\":\"ready\"}");
  }
  size_t read(uint8_t* out, size_t size) override { return state_->output.read(out, size); }
  bool write(const std::vector<uint8_t>& bytes) override {
    if (state_->ended || bytes.size() < 13) return false;
    wire::Frame frame; if (!wire::decode(bytes.data() + 4, bytes.size() - 4, frame)) return false;
    Json json = JsonParser::parse(frame.header); const auto type = json.get("type").string();
    if (type == "mount") reply("{\"type\":\"mounted\",\"token\":" + jsonQuote(json.get("token").string()) + ",\"letter\":\"Z\"}");
    else if (type == "unmount") reply("{\"type\":\"unmounted\",\"token\":" + jsonQuote(json.get("token").string()) + "}");
    else if (type == "stop") closeInput();
    return true;
  }
  void closeInput() override { state_->ended = true; state_->output.close(); }
  bool wait(unsigned) override { return eventually([&] { return state_->ended.load(); }, 1000); }
  void terminate() override { ++state_->terminated; closeInput(); }
 private:
  std::shared_ptr<SimulatedProcessState> state_;
  void reply(const std::string& text) { const auto bytes = wire::encode(wire::controlFrame(text)); state_->output.write(bytes.data(), bytes.size()); }
};

// The worker queue is independent of the helper control channel. Hold a
// request in the sole worker so a control change can overtake a write.
void queuedBridgeCalls() {
  for (const std::string action : {"keep", "unmount", "replace", "stop", "lost", "readonly", "regrant", "initial-ro"}) {
    std::cerr << "[queued bridge: " << action << "]\n";
    const bool restricted = action == "readonly" || action == "regrant" || action == "initial-ro";
    Mem pc; pc.file("queued.txt", "A");
    auto state = std::make_shared<SimulatedProcessState>();
    SimulatedProcess helper(state, "ready");
    fs::PipeBackend calls([&](const std::vector<uint8_t>& bytes) {
      state->output.write(bytes.data(), bytes.size()); return true;
    });
    fs::FsBridge bridge(pc, [&](uint8_t* b, size_t n) { return helper.read(b, n); },
      [&](const std::vector<uint8_t>& bytes) {
        wire::Frame frame;
        if (bytes.size() < 13 || !wire::decode(bytes.data() + 4, bytes.size() - 4, frame)) return false;
        if (frame.kind != wire::Kind::result) return helper.write(bytes);
        calls.deliver(frame); return true;
      }, [&] { helper.closeInput(); }, {}, 1);
    const auto timeout = std::chrono::seconds(2);
    CHECK(bridge.waitReady(timeout).empty());
    fs::FsShare share{std::string(sharePrefix) + randomToken(), "docs", "Documents", action == "initial-ro"};
    CHECK(bridge.mount(share, timeout).letter == "Z");

    Call stat; stat.op = Op::stat; stat.share = share.id; stat.path = "queued.txt";
    pc.hold = true;
    auto active = calls.submit(stat);
    CHECK(eventually([&] { return pc.inflight == 1; }));
    Call write; write.op = Op::write; write.share = share.id; write.path = stat.path; write.data = {'B'};
    auto queued = calls.submit(write);
    CHECK(eventually([&] { return bridge.served() == 2; }));
    CHECK_EQ(pc.count(Op::write), 0u);

    std::future<Result> queuedRead;
    if (restricted) {
      Call read = stat; read.op = Op::read; read.length = 1;
      queuedRead = calls.submit(read);
      CHECK(eventually([&] { return bridge.served() == 3; }));
      if (action != "initial-ro") bridge.setReadOnly(share.token, true);
      if (action == "regrant") bridge.setReadOnly(share.token, false);
    }
    if (action == "keep") bridge.setReadOnly(share.token, false); // same mode, no revocation
    if (action == "unmount" || action == "replace") CHECK(bridge.unmount(share.token, timeout));
    if (action == "replace") {
      share.token = std::string(sharePrefix) + randomToken();
      CHECK(bridge.mount(share, timeout).letter == "Z");
    }
    if (action == "stop") { bridge.signalStop(); calls.close(); }
    if (action == "lost") { helper.closeInput(); CHECK(eventually([&] { return !bridge.alive(); })); }
    pc.hold = false;
    if (active.wait_for(timeout) != std::future_status::ready || queued.wait_for(timeout) != std::future_status::ready) {
      CHECK(false); calls.close();
    }
    const auto first = active.get(), result = queued.get();
    if (action == "stop") bridge.stop();
    CHECK(first.ok() == (action != "stop"));
    if (action == "keep") CHECK(result.ok());
    else if (restricted) CHECK(result.error == "drive_read_only");
    else if (action == "stop" || action == "lost") CHECK(result.error == "drive_unavailable");
    else CHECK(result.error == "drive_share_unknown");
    CHECK_EQ(pc.count(Op::write), action == "keep" ? 1u : 0u);
    CHECK(pc.content(stat.path) == (action == "keep" ? "B" : "A"));
    if (restricted) {
      CHECK(queuedRead.wait_for(timeout) == std::future_status::ready && queuedRead.get().data == std::vector<uint8_t>{'A'});
      if (action != "regrant") {
        auto refused = calls.submit(write);
        CHECK(refused.wait_for(timeout) == std::future_status::ready && refused.get().error == "drive_read_only");
        CHECK_EQ(pc.count(Op::write), 0u);
        Call ask = stat; ask.write = true;
        auto asked = calls.submit(ask), looked = calls.submit(stat);
        CHECK(asked.wait_for(timeout) == std::future_status::ready && asked.get().error == "drive_read_only");
        CHECK(looked.wait_for(timeout) == std::future_status::ready && looked.get().ok());
        Call flush = stat; flush.op = Op::flush;
        auto flushed = calls.submit(flush);
        CHECK(flushed.wait_for(timeout) == std::future_status::ready && flushed.get().ok());
        bridge.setReadOnly(share.token, false);
      }
    }
    if (action == "replace" || restricted) {
      write.data = {'C'};
      auto fresh = calls.submit(write);
      CHECK(fresh.wait_for(timeout) == std::future_status::ready && fresh.get().ok());
      CHECK_EQ(pc.count(Op::write), 1u);
      CHECK(pc.content(stat.path) == "C");
    }
    bridge.stop();
  }
}

void mounterStartupAndRecovery() {
  Mem pc; const fs::FsShare requested{std::string(sharePrefix) + randomToken(), "docs", "Documents", false};
  for (const std::string mode : {"unavailable", "eof"}) {
    auto process = std::make_shared<SimulatedProcessState>(); std::atomic<unsigned> lost{0};
    fs::WinFspMounter mounter([&](DWORD) { return std::make_shared<SimulatedProcess>(process, mode); }, std::chrono::milliseconds(100));
    mounter.onLost([&] { ++lost; mounter.onLost({}); });  // callback may acquire mounter state
    std::promise<std::vector<fs::FsMountResult>> complete; auto result = complete.get_future();
    std::thread startup([&] { complete.set_value(mounter.map(149, pc, {requested})); });
    if (result.wait_for(std::chrono::seconds(2)) != std::future_status::ready) {
      std::cerr << "FAIL: early helper exit deadlocked startup/fallback\n"; std::exit(1);
    }
    const auto outcomes = result.get(); startup.join();
    CHECK(outcomes.size() == 1 && outcomes[0].letter.empty() && outcomes[0].error == "drive_helper_failed");
    CHECK(lost == 0); CHECK(process->ended); mounter.stop();
  }
  std::vector<std::shared_ptr<SimulatedProcessState>> processes; std::vector<DWORD> sessions; std::atomic<unsigned> lost{0};
  fs::WinFspMounter mounter([&](DWORD session) {
    sessions.push_back(session); auto process = std::make_shared<SimulatedProcessState>(); processes.push_back(process);
    return std::make_shared<SimulatedProcess>(process, "ready");
  }, std::chrono::milliseconds(500));
  mounter.onLost([&] { ++lost; mounter.onLost({}); });
  CHECK(mounter.map(149, pc, {requested})[0].letter == "Z");
  CHECK(mounter.map(149, pc, {requested})[0].letter == "Z" && sessions.size() == 1);
  CHECK(mounter.map(150, pc, {requested})[0].letter == "Z" && sessions == std::vector<DWORD>({149, 150}));
  CHECK(processes[0]->ended); CHECK(lost == 0);  // replacing a session is intentional, never a channel loss
  processes.back()->output.close(); CHECK(eventually([&] { return lost == 1; }));
  CHECK(mounter.map(150, pc, {requested})[0].letter == "Z" && sessions.size() == 3);
  mounter.stop(); CHECK(processes.back()->ended);
}

void helperFramesAreSerialized() {
  Mem pc; pc.file("a.txt", "data"); FakeFsp fsp; const auto api = fsp.api(); Link2 link;
  std::atomic<unsigned> writers{0}, peak{0}; std::atomic<bool> mountedWrite{false};
  fs::Helper helper(api, {[&](uint8_t* b, size_t n) { return link.toHelper.read(b, n); }, [&](const std::vector<uint8_t>& bytes) {
    const unsigned active = ++writers; unsigned old = peak; while (active > old && !peak.compare_exchange_weak(old, active)) {}
    wire::Frame frame; const bool parsed = wire::decode(bytes.data() + 4, bytes.size() - 4, frame);
    if (parsed && frame.kind == wire::Kind::control && JsonParser::parse(frame.header).get("type").string() == "mounted") { mountedWrite = true; Sleep(60); }
    link.toService.write(bytes.data(), bytes.size()); --writers; return true;
  }}, currentSid());
  std::thread helperThread([&] { helper.run(); });
  fs::FsBridge bridge(pc, [&](uint8_t* b, size_t n) { return link.toService.read(b, n); }, [&](const std::vector<uint8_t>& bytes) { link.toHelper.write(bytes.data(), bytes.size()); return true; }, [&] { link.toHelper.close(); });
  CHECK(bridge.waitReady(std::chrono::seconds(2)).empty());
  std::thread mount([&] { bridge.mount({std::string(sharePrefix) + randomToken(), "docs", "Documents", false}, std::chrono::seconds(2)); });
  CHECK(eventually([&] { return mountedWrite.load(); }));
  Vol v(fsp); PVOID file = nullptr; FSP_FSCTL_FILE_INFO info{};
  CHECK_EQ(v.open(L"\\a.txt", &file, &info), 0); v.close(file); mount.join(); CHECK_EQ(peak.load(), 1u);
  bridge.signalStop(); helperThread.join(); link.toService.close(); bridge.stop();
}

void helperQueuesAreBounded() {
  fs::PipeBackend pipe([](const std::vector<uint8_t>&) { return true; }); Call c; c.op = Op::stat; c.share = "docs";
  std::vector<std::future<Result>> pending;
  for (size_t i = 0; i < wire::maxQueuedCalls; ++i) pending.push_back(pipe.submit(c));
  CHECK_EQ(pipe.pending(), wire::maxQueuedCalls); CHECK(pipe.submit(c).get().error == "drive_busy");
  pipe.close(); for (auto& future : pending) CHECK(future.get().error == "drive_unavailable");
  fs::Workers workers(0); for (size_t i = 0; i < wire::maxQueuedCalls; ++i) CHECK(workers.post([] {}));
  CHECK(!workers.post([] {})); workers.stop();
}

// ---- the orchestrator with a fake WinFsp mounter ------------------------------------------
class FakeLink final : public Link {
 public:
  std::mutex mutex; std::condition_variable changed; std::vector<std::string> texts; bool aborted = false, started = false, refuse = false; int starts = 0; std::vector<std::vector<uint8_t>> binaries; Channel::Text text; Channel::Binary binary; Channel::Closed closed;
  void start(const Credentials&, const std::string&, const std::string&, Channel::Text t, Channel::Binary b, Channel::Closed c) override { { std::lock_guard lock(mutex); aborted = false; texts.clear(); binaries.clear(); } text = std::move(t); binary = std::move(b); closed = std::move(c); started = true; ++starts; }
  bool refused() const override { return refuse; }
  bool sendText(std::string value) override { std::lock_guard lock(mutex); if (aborted) return false; texts.push_back(std::move(value)); changed.notify_all(); return true; }
  bool sendBinary(std::vector<uint8_t> value) override { std::lock_guard lock(mutex); if (aborted) return false; binaries.push_back(std::move(value)); changed.notify_all(); return true; }
  void abort() override { { std::lock_guard lock(mutex); aborted = true; } changed.notify_all(); }
  void stop() override { abort(); if (closed) closed(); }
  std::optional<std::string> wait(const std::function<bool(const std::string&)>& match, int ms = 5000) { std::unique_lock lock(mutex); std::optional<std::string> found; changed.wait_for(lock, std::chrono::milliseconds(ms), [&] { for (const auto& item : texts) if (match(item)) { found = item; return true; } return false; }); return found; }
};
class FakeMounter final : public Mounter {
 public:
  std::mutex mutex; std::vector<std::vector<std::string>> unmapped; std::vector<std::vector<std::pair<std::string, std::string>>> mapped; int prepared = 0, swept = 0; std::string prepareError; char next = 'R';
  std::string prepare() override { std::lock_guard lock(mutex); ++prepared; return prepareError; }
  void sweep(DWORD) override { std::lock_guard lock(mutex); ++swept; }
  std::vector<MountResult> map(DWORD, uint16_t, const std::vector<std::pair<std::string, std::string>>& shares) override { std::lock_guard lock(mutex); mapped.push_back(shares); std::vector<MountResult> out; for (const auto& [token, label] : shares) { (void)label; out.push_back(MountResult{token, std::string(1, next--), {}}); } return out; }
  void unmap(DWORD, const std::vector<std::string>& tokens) override { std::lock_guard lock(mutex); unmapped.push_back(tokens); }
};
class FakeFs final : public fs::FsMounter {
 public:
  std::mutex mutex; bool usable = true; std::vector<std::vector<fs::FsShare>> mapped; std::vector<std::vector<std::string>> unmapped; std::vector<std::pair<std::string, bool>> readOnly; int stops = 0; Backend* backend = nullptr; char next = 'Z'; std::function<void()> lost, mapping;
  bool available() override { return usable; }
  std::vector<fs::FsMountResult> map(DWORD, Backend& b, const std::vector<fs::FsShare>& shares) override {
    std::function<void()> first; { std::lock_guard lock(mutex); first = mapping; } if (first) first();
    std::lock_guard lock(mutex); backend = &b; mapped.push_back(shares); std::vector<fs::FsMountResult> out;
    for (const auto& s : shares) { fs::FsMountResult r; r.token = s.token; if (s.label == "NoLetter") { r.error = "drive_letter_unavailable"; r.status = uint32_t(STATUS_NO_SUCH_DEVICE); } else if (s.label == "Broken") { r.error = "drive_map_failed"; r.status = uint32_t(STATUS_ACCESS_DENIED); } else r.letter = std::string(1, next--); out.push_back(r); }
    return out; }
  void setReadOnly(const std::string& token, bool value) override { std::lock_guard lock(mutex); readOnly.emplace_back(token, value); }
  void unmap(const std::vector<std::string>& tokens) override { std::lock_guard lock(mutex); unmapped.push_back(tokens); }
  void stop() override { std::lock_guard lock(mutex); ++stops; }
  void onLost(std::function<void()> f) override { std::lock_guard lock(mutex); lost = std::move(f); }
};
const char* readyJson(const std::string& session) { static std::string text; text = "{\"type\":\"drive.ready\",\"sessionId\":\"" + session + "\",\"protocol\":\"drive-v1\",\"limits\":{\"maxShares\":8,\"chunkBytes\":262144,\"maxInFlight\":8,\"listPage\":256,\"maxPath\":1024,\"maxName\":255,\"maxDepth\":64}}"; return text.c_str(); }

void orchestrator() {
  Credentials credentials; credentials.origin = L"https://broker.example"; credentials.token = std::string(43, 'a');
  const std::string session = "11111111-2222-3333-4444-555555555555", url = "wss://broker.example/api/v1/hosts/sessions/" + session + "/drive";
  // 1. driveFs granted: WinFsp serves the shares; the one that cannot be mounted falls back to WebDAV.
  {
    auto linkOwned = std::make_unique<FakeLink>(); auto mounterOwned = std::make_unique<FakeMounter>(); auto fsOwned = std::make_unique<FakeFs>();
    auto& link = *linkOwned; auto& mounter = *mounterOwned; auto& fsm = *fsOwned;
    Redirection redirection(std::move(linkOwned), std::move(mounterOwned), std::chrono::milliseconds(3000), std::move(fsOwned));
    redirection.start(credentials, session, url, 1, true);
    link.text(readyJson(session));
    link.text("{\"type\":\"drive.shares\",\"shares\":[{\"id\":\"docs\",\"name\":\"Documents\",\"readOnly\":false},{\"id\":\"pics\",\"name\":\"Pictures\",\"readOnly\":true},{\"id\":\"broken\",\"name\":\"Broken\",\"readOnly\":false},{\"id\":\"full\",\"name\":\"NoLetter\",\"readOnly\":false}]}");
    const auto mounted = link.wait([](const std::string& t) { return t.find("\"state\":\"mapped\"") != std::string::npos && t.find("\"pending\"") == std::string::npos; });
    CHECK(mounted.has_value());
    if (mounted) CHECK(mounted->find("{\"id\":\"docs\",\"state\":\"mapped\",\"letter\":\"Z\"}") != std::string::npos && mounted->find("{\"id\":\"pics\",\"state\":\"mapped\",\"letter\":\"Y\"}") != std::string::npos && mounted->find("{\"id\":\"broken\",\"state\":\"mapped\",\"letter\":\"R\"}") != std::string::npos && mounted->find("{\"id\":\"full\",\"state\":\"mapped\",\"letter\":\"Q\"}") != std::string::npos);
    { std::lock_guard lock(fsm.mutex); CHECK(fsm.mapped.size() == 1 && fsm.mapped[0].size() == 4 && fsm.backend != nullptr);
      std::map<std::string, fs::FsShare> byId; for (const auto& s : fsm.mapped[0]) byId[s.id] = s;
      CHECK(byId["pics"].readOnly && !byId["docs"].readOnly && shareToken(byId["docs"].token) && byId["docs"].label == "Documents" && byId["docs"].token != byId["pics"].token); }
    { std::lock_guard lock(mounter.mutex); CHECK(mounter.prepared == 1 && mounter.mapped.size() == 1 && mounter.mapped[0].size() == 2); }   // only the two that WinFsp could not mount; WebClient touched once
    // Read-only switch: the live WinFsp volume is told; the WebDAV one is not.
    link.text("{\"type\":\"drive.shares\",\"shares\":[{\"id\":\"docs\",\"name\":\"Documents\",\"readOnly\":true},{\"id\":\"pics\",\"name\":\"Pictures\",\"readOnly\":true},{\"id\":\"broken\",\"name\":\"Broken\",\"readOnly\":true},{\"id\":\"full\",\"name\":\"NoLetter\",\"readOnly\":false}]}");
    CHECK(eventually([&] { std::lock_guard lock(fsm.mutex); return fsm.readOnly.size() == 1; }));
    { std::lock_guard lock(fsm.mutex); CHECK(fsm.readOnly[0].first == redirection.token("docs") && fsm.readOnly[0].second); }
    // Withdrawn: the right mounter unmaps it.
    const auto docsToken = redirection.token("docs"), brokenToken = redirection.token("broken");
    link.text("{\"type\":\"drive.shares\",\"shares\":[{\"id\":\"pics\",\"name\":\"Pictures\",\"readOnly\":true},{\"id\":\"full\",\"name\":\"NoLetter\",\"readOnly\":false}]}");
    CHECK(eventually([&] { std::lock_guard lock(fsm.mutex); std::lock_guard lock2(mounter.mutex); return fsm.unmapped.size() == 1 && mounter.unmapped.size() == 1; }));
    { std::lock_guard lock(fsm.mutex); CHECK(fsm.unmapped[0] == std::vector<std::string>{docsToken}); }
    { std::lock_guard lock(mounter.mutex); CHECK(mounter.unmapped[0] == std::vector<std::string>{brokenToken}); }
    // The channel ends: everything left is unmapped by its own mounter and the helper is stopped.
    link.closed();
    CHECK(eventually([&] { std::lock_guard lock(fsm.mutex); return fsm.stops == 1 && fsm.unmapped.size() == 2; }));
    { std::lock_guard lock(fsm.mutex); CHECK(fsm.unmapped[1] == std::vector<std::string>{redirection.token("pics")}); }
    redirection.stop();
  }
  // 2. A WinFsp-only success never starts the WebClient service.
  {
    auto linkOwned = std::make_unique<FakeLink>(); auto mounterOwned = std::make_unique<FakeMounter>(); mounterOwned->prepareError = "drive_webclient_unavailable"; auto fsOwned = std::make_unique<FakeFs>();
    auto& link = *linkOwned; auto& mounter = *mounterOwned;
    Redirection redirection(std::move(linkOwned), std::move(mounterOwned), std::chrono::milliseconds(3000), std::move(fsOwned));
    redirection.start(credentials, session, url, 1, true); link.text(readyJson(session));
    link.text("{\"type\":\"drive.shares\",\"shares\":[{\"id\":\"docs\",\"name\":\"Documents\",\"readOnly\":false}]}");
    CHECK(link.wait([](const std::string& t) { return t.find("{\"id\":\"docs\",\"state\":\"mapped\",\"letter\":\"Z\"}") != std::string::npos; }).has_value());
    { std::lock_guard lock(mounter.mutex); CHECK(mounter.prepared == 0 && mounter.swept == 0 && mounter.mapped.empty()); }
    redirection.stop();
  }
  // 3. WinFsp not usable (or not granted): the unchanged WebDAV path, WinFsp untouched.
  for (const bool granted : {true, false}) {
    auto linkOwned = std::make_unique<FakeLink>(); auto mounterOwned = std::make_unique<FakeMounter>(); auto fsOwned = std::make_unique<FakeFs>(); fsOwned->usable = false;
    auto& link = *linkOwned; auto& mounter = *mounterOwned; auto& fsm = *fsOwned;
    Redirection redirection(std::move(linkOwned), std::move(mounterOwned), std::chrono::milliseconds(3000), std::move(fsOwned));
    redirection.start(credentials, session, url, 1, granted); link.text(readyJson(session));
    link.text("{\"type\":\"drive.shares\",\"shares\":[{\"id\":\"docs\",\"name\":\"Documents\",\"readOnly\":false}]}");
    CHECK(link.wait([](const std::string& t) { return t.find("{\"id\":\"docs\",\"state\":\"mapped\",\"letter\":\"R\"}") != std::string::npos; }).has_value());
    { std::lock_guard lock(mounter.mutex); CHECK(mounter.prepared == 1 && mounter.swept == 1 && mounter.mapped.size() == 1); }
    { std::lock_guard lock(fsm.mutex); CHECK(fsm.mapped.empty()); }
    redirection.stop();
  }
  // 4. Granted and usable but the session did not negotiate driveFs: WinFsp is never used.
  {
    auto linkOwned = std::make_unique<FakeLink>(); auto mounterOwned = std::make_unique<FakeMounter>(); auto fsOwned = std::make_unique<FakeFs>();
    auto& link = *linkOwned; auto& fsm = *fsOwned;
    Redirection redirection(std::move(linkOwned), std::move(mounterOwned), std::chrono::milliseconds(3000), std::move(fsOwned));
    redirection.start(credentials, session, url, 1, false); link.text(readyJson(session));
    link.text("{\"type\":\"drive.shares\",\"shares\":[{\"id\":\"docs\",\"name\":\"Documents\",\"readOnly\":false}]}");
    CHECK(link.wait([](const std::string& t) { return t.find("\"state\":\"mapped\"") != std::string::npos; }).has_value());
    { std::lock_guard lock(fsm.mutex); CHECK(fsm.mapped.empty()); }
    redirection.stop();
  }
  // What revision 2 brought is asked only where drive.ready says that it holds; a later one says so too, and includes it. One op of it
  // has an older word of its own, which a server or an app that knows no revision still goes by.
  for (const std::string said : {",\"fsRevision\":2", ",\"fsRevision\":3", ",\"deletable\":true", "", ",\"fsRevision\":1", ",\"fsRevision\":\"2\"", ",\"deletable\":false", ",\"deletable\":1"}) {
    const bool second = said == ",\"fsRevision\":2" || said == ",\"fsRevision\":3", answers = second || said == ",\"deletable\":true";
    auto linkOwned = std::make_unique<FakeLink>(); auto fsOwned = std::make_unique<FakeFs>(); auto& link = *linkOwned; auto& fsm = *fsOwned;
    Redirection redirection(std::move(linkOwned), std::make_unique<FakeMounter>(), std::chrono::milliseconds(3000), std::move(fsOwned));
    redirection.start(credentials, session, url, 1, true); std::string ready = readyJson(session); ready.insert(ready.size() - 1, said); link.text(ready);
    link.text("{\"type\":\"drive.shares\",\"shares\":[{\"id\":\"docs\",\"name\":\"Documents\",\"readOnly\":false}]}");
    CHECK(link.wait([](const std::string& t) { return t.find("\"state\":\"mapped\"") != std::string::npos; }).has_value());
    Backend* pc = nullptr; { std::lock_guard lock(fsm.mutex); pc = fsm.backend; } CHECK(pc != nullptr);
    if (pc) {
      Call ask; ask.op = Op::deletable; ask.share = "docs"; ask.path = "a.txt"; auto asked = pc->submit(ask);
      CHECK(link.wait([](const std::string& t) { return t.find("\"op\":\"deletable\"") != std::string::npos; }, answers ? 5000 : 50).has_value() == answers);
      if (answers) link.text("{\"type\":\"drive.response\",\"id\":1,\"ok\":false,\"error\":\"drive_busy\"}");
      CHECK(asked.get().error == (answers ? "drive_busy" : "drive_unsupported"));
      Call look; look.op = Op::stat; look.share = "docs"; look.path = "a.txt"; look.write = true;
      if (!second) CHECK(pc->submit(look).get().error == "drive_unsupported");
    }
    redirection.stop();
  }
  // 5. The helper ending on its own ends the drive channel (the stream continues, the user reconnects to share again).
  {
    auto linkOwned = std::make_unique<FakeLink>(); auto fsOwned = std::make_unique<FakeFs>(); auto& link = *linkOwned; auto& fsm = *fsOwned;
    Redirection redirection(std::move(linkOwned), std::make_unique<FakeMounter>(), std::chrono::milliseconds(3000), std::move(fsOwned));
    redirection.start(credentials, session, url, 1, true); link.text(readyJson(session));
    std::function<void()> lost; { std::lock_guard lock(fsm.mutex); lost = fsm.lost; } CHECK(static_cast<bool>(lost));
    if (lost) lost(); CHECK(link.aborted);
    redirection.stop();
  }
}

// ---- drive-hold-v1: the drives outlive a channel that only lost its transport ------------------
void holds() {
  Credentials credentials; credentials.origin = L"https://broker.example"; credentials.token = std::string(43, 'a');
  const std::string session = "11111111-2222-3333-4444-555555555555", url = "wss://broker.example/api/v1/hosts/sessions/" + session + "/drive";
  const std::string both = "{\"type\":\"drive.shares\",\"shares\":[{\"id\":\"docs\",\"name\":\"Documents\",\"readOnly\":false},{\"id\":\"pics\",\"name\":\"Pictures\",\"readOnly\":true}]}";
  const std::string one = "{\"type\":\"drive.shares\",\"shares\":[{\"id\":\"docs\",\"name\":\"Documents\",\"readOnly\":true}]}";
  struct Rig {
    FakeLink* link; FakeFs* fs; FakeMounter* dav; std::unique_ptr<Redirection> drives; std::mutex mutex; std::vector<bool> ends;
    Rig(bool listens = true) {
      auto l = std::make_unique<FakeLink>(); auto m = std::make_unique<FakeMounter>(); auto f = std::make_unique<FakeFs>(); link = l.get(); fs = f.get(); dav = m.get();
      drives = std::make_unique<Redirection>(std::move(l), std::move(m), std::chrono::milliseconds(3000), std::move(f));
      if (listens) drives->onEnded([this](bool transient) { std::lock_guard lock(mutex); ends.push_back(transient); });
    }
    std::vector<bool> ended() { std::lock_guard lock(mutex); return ends; }
    size_t unmapped() { std::lock_guard lock(fs->mutex); return fs->unmapped.size(); }
    size_t mapped() { std::lock_guard lock(fs->mutex); return fs->mapped.size(); }
    int stops() { std::lock_guard lock(fs->mutex); return fs->stops; }
    size_t sent() { std::lock_guard lock(link->mutex); return link->binaries.size(); }
    bool said(const std::string& text) { return link->wait([&](const std::string& item) { return item.find(text) != std::string::npos; }).has_value(); }
    std::future<Result> write(const std::string& share, uint8_t value) { Call call; call.op = Op::write; call.share = share; call.path = "a.bin"; call.offset = 3; call.data = {value}; return fs->backend->submit(call); }
    void done(uint32_t id) { link->text("{\"type\":\"drive.response\",\"id\":" + std::to_string(id) + ",\"ok\":true}"); }
  };
  const std::string letters = "{\"id\":\"docs\",\"state\":\"mapped\",\"letter\":\"Z\"},{\"id\":\"pics\",\"state\":\"mapped\",\"letter\":\"Y\"}";
  const auto waits = [](std::future<Result>& future) { return future.wait_for(std::chrono::milliseconds(0)) == std::future_status::timeout; };
  const auto begin = [&](Rig& rig) { rig.drives->start(credentials, session, url, 1, true); rig.link->text(readyJson(session)); rig.link->text(both); CHECK(rig.said(letters)); };
  // 1. A copy over a lost channel: the write that had no answer is sent again, the drives never left.
  {
    Rig rig; begin(rig); const auto docs = rig.drives->token("docs"), pics = rig.drives->token("pics");
    auto before = rig.write("docs", 7); CHECK(rig.sent() == 1);
    rig.link->text("{\"type\":\"drive.error\",\"reason\":\"drive_stream_away\"}"); CHECK(rig.link->aborted); rig.link->closed();
    CHECK(rig.ended() == std::vector<bool>{true} && rig.drives->held());
    auto during = rig.write("docs", 8);
    // A dial that fails changes nothing.
    rig.drives->redial(); rig.link->closed(); CHECK(rig.ended() == (std::vector<bool>{true, true}) && rig.drives->held() && waits(before) && waits(during));
    rig.drives->redial(); CHECK(rig.link->starts == 3);
    // Nothing is asked before the client has offered its folders on this channel.
    rig.link->text(readyJson(session)); Sleep(50); CHECK(rig.sent() == 0 && rig.drives->held());
    rig.link->text(both); CHECK(!rig.drives->held() && rig.sent() == 2 && rig.said(letters));
    { std::lock_guard lock(rig.link->mutex); CHECK(rig.link->binaries.size() == 2 && rig.link->binaries[0].back() == 7 && rig.link->binaries[1].back() == 8 && rig.link->binaries[0][1] == 3 && rig.link->binaries[1][1] == 4); }
    rig.done(3); rig.done(4); CHECK(before.get().ok() && during.get().ok());
    CHECK(rig.unmapped() == 0 && rig.mapped() == 1 && rig.stops() == 0 && rig.drives->token("docs") == docs && rig.drives->token("pics") == pics);
    // The next loss is held again. A folder that is not offered any more goes, a mode that changed is applied.
    rig.link->closed(); CHECK(rig.drives->held()); rig.drives->redial(); rig.link->text(readyJson(session)); rig.link->text(one);
    CHECK(eventually([&] { std::lock_guard lock(rig.fs->mutex); return rig.fs->unmapped.size() == 1 && rig.fs->readOnly.size() == 1; }));
    { std::lock_guard lock(rig.fs->mutex); CHECK(rig.fs->unmapped[0] == std::vector<std::string>{pics} && rig.fs->readOnly[0] == (std::pair<std::string, bool>{docs, true})); }
    // The stream ends while the drives wait: at once as always.
    rig.link->closed(); CHECK(rig.drives->held()); auto left = rig.write("docs", 9); const auto at = GetTickCount64(); rig.drives->stop();
    CHECK(left.get().error == "drive_unavailable" && GetTickCount64() - at < 2000 && rig.unmapped() == 2 && rig.stops() == 1 && rig.ended().size() == 4);
  }
  // 2. No channel comes back in time: the drives end, what waited fails, and a later channel maps the folders as new.
  {
    Rig rig; rig.drives->holdFor(std::chrono::milliseconds(150)); begin(rig); auto waiting = rig.write("docs", 1); rig.link->closed();
    CHECK(waiting.get().error == "drive_unavailable"); CHECK(eventually([&] { return rig.unmapped() == 1 && rig.stops() == 1; })); CHECK(!rig.drives->held());
    { std::lock_guard lock(rig.fs->mutex); CHECK(rig.fs->unmapped[0].size() == 2); rig.fs->next = 'Z'; }
    rig.drives->redial(); rig.link->text(readyJson(session)); rig.link->text(both); CHECK(rig.said(letters) && rig.mapped() == 2);
    auto next = rig.write("docs", 2); rig.done(1); CHECK(next.get().ok()); rig.drives->stop();
  }
  // 3. The time ends while the next channel is on its way, before or after it is ready: it goes on as a fresh one.
  for (const bool readyFirst : {false, true}) {
    Rig rig; rig.drives->holdFor(std::chrono::milliseconds(150)); begin(rig); auto waiting = rig.write("docs", 1); rig.link->closed();
    rig.drives->redial(); if (readyFirst) rig.link->text(readyJson(session));
    CHECK(waiting.get().error == "drive_unavailable"); CHECK(eventually([&] { return rig.unmapped() >= 1; })); CHECK(!rig.link->aborted && rig.stops() == 0);
    { std::lock_guard lock(rig.fs->mutex); rig.fs->next = 'Z'; }
    if (!readyFirst) rig.link->text(readyJson(session));
    rig.link->text(both); CHECK(rig.said(letters) && rig.mapped() == 2);
    auto next = rig.write("docs", 2); CHECK(rig.sent() == 1); rig.done(2); CHECK(next.get().ok()); rig.drives->stop();
  }
  // 4. Ends that are final: a refusal of the next dial, a reason of the pair's own, the helper that ended, a PC that did not answer.
  {
    Rig rig; begin(rig); rig.link->closed(); CHECK(rig.drives->held()); rig.link->refuse = true; rig.drives->redial(); rig.link->closed();
    CHECK(!rig.drives->held() && rig.ended() == (std::vector<bool>{true, false})); CHECK(eventually([&] { return rig.unmapped() == 1 && rig.stops() == 1; }));
  }
  {
    Rig rig; begin(rig); rig.link->text("{\"type\":\"drive.error\",\"reason\":\"drive_policy_changed\"}"); rig.link->closed();
    CHECK(!rig.drives->held() && rig.ended() == std::vector<bool>{false}); CHECK(eventually([&] { return rig.unmapped() == 1; }));
  }
  {
    Rig rig; begin(rig); rig.link->closed(); CHECK(rig.drives->held()); auto waiting = rig.write("docs", 1);
    std::function<void()> lost; { std::lock_guard lock(rig.fs->mutex); lost = rig.fs->lost; } lost();
    CHECK(!rig.drives->held() && waiting.get().error == "drive_unavailable" && rig.ended() == (std::vector<bool>{true, false}));
  }
  {
    Rig rig; begin(rig); rig.link->text("{\"type\":\"drive.error\",\"reason\":\"drive_timeout\"}"); rig.link->closed();
    CHECK(!rig.drives->held() && rig.ended() == std::vector<bool>{true}); CHECK(eventually([&] { return rig.unmapped() == 1; }));
  }
  // 5. A session that does not dial again holds nothing, and neither does one whose only drives are WebDAV ones.
  { Rig rig(false); begin(rig); rig.link->closed(); CHECK(!rig.drives->held()); CHECK(eventually([&] { return rig.unmapped() == 1; })); }
  {
    Rig rig; rig.fs->usable = false; rig.drives->start(credentials, session, url, 1, true); rig.link->text(readyJson(session)); rig.link->text(one); CHECK(rig.said("\"state\":\"mapped\""));
    rig.link->closed(); CHECK(!rig.drives->held()); CHECK(eventually([&] { std::lock_guard lock(rig.dav->mutex); return rig.dav->unmapped.size() == 1; }));
  }
  // 6. A WebDAV drive beside a held one goes at once and is mapped again.
  {
    Rig rig; rig.drives->start(credentials, session, url, 1, true); rig.link->text(readyJson(session));
    const std::string mixed = "{\"type\":\"drive.shares\",\"shares\":[{\"id\":\"docs\",\"name\":\"Documents\",\"readOnly\":false},{\"id\":\"dav\",\"name\":\"Broken\",\"readOnly\":false}]}";
    rig.link->text(mixed); CHECK(rig.said("{\"id\":\"docs\",\"state\":\"mapped\"") && rig.said("{\"id\":\"dav\",\"state\":\"mapped\""));
    const auto docs = rig.drives->token("docs"), dav = rig.drives->token("dav"); rig.link->closed(); CHECK(rig.drives->held());
    CHECK(eventually([&] { std::lock_guard lock(rig.dav->mutex); return rig.dav->unmapped.size() == 1 && rig.dav->unmapped[0] == std::vector<std::string>{dav}; }));
    rig.drives->redial(); rig.link->text(readyJson(session)); rig.link->text(mixed); CHECK(rig.said("{\"id\":\"dav\",\"state\":\"mapped\"")); CHECK(rig.drives->token("docs") == docs && rig.drives->token("dav") != dav && rig.unmapped() == 0);
    rig.drives->stop();
  }
  // 7. A folder is being mapped when the channel is lost and is there before the next one is ready: the relay takes
  // nothing from this side until then, so the client hears of it after its own offer.
  {
    Rig rig; rig.drives->start(credentials, session, url, 1, true); rig.link->text(readyJson(session)); rig.link->text(one); CHECK(rig.said("{\"id\":\"docs\",\"state\":\"mapped\",\"letter\":\"Z\"}"));
    std::promise<void> entered, go; auto held = go.get_future().share(); std::atomic<bool> told{false};
    { std::lock_guard lock(rig.fs->mutex); rig.fs->mapping = [&, held] { if (!told.exchange(true)) entered.set_value(); held.wait(); }; }
    rig.link->text(both); CHECK(entered.get_future().wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    rig.link->closed(); CHECK(rig.drives->held()); rig.drives->redial(); go.set_value();
    CHECK(eventually([&] { return rig.mapped() == 2; })); Sleep(50);
    { std::lock_guard lock(rig.link->mutex); CHECK(rig.link->texts.empty() && !rig.link->aborted); }
    rig.link->text(readyJson(session)); Sleep(50); { std::lock_guard lock(rig.link->mutex); CHECK(rig.link->texts.empty()); }
    rig.link->text(both); CHECK(rig.said(letters) && rig.unmapped() == 0 && rig.mapped() == 2); rig.drives->stop();
  }
}

// ---- installing WinFsp (setup_winfsp.hpp) ----------------------------------------------------
void installer() {
  using namespace multitap::winfsp;
  CHECK(parseVersion("2.1.25156") == std::optional<Version>(Version{2, 1, 25156}));
  CHECK(parseVersion("2.1.25156.0") == std::optional<Version>(Version{2, 1, 25156}));
  for (const char* bad : {"", "2", "2.1", "2.1.x", "2.1.25156.7", "2.1.25156.", ".2.1.1", "2..1", "99999999999.1.1", "2.1.25156 beta"}) CHECK(!parseVersion(bad));
  CHECK(*parseVersion("2.0.99999") < *parseVersion("2.1.0")); CHECK(*parseVersion("2.1.25155") < *parseVersion("2.1.25156")); CHECK(!(*parseVersion("2.1.25156") < *parseVersion("2.1.25156")));
  const auto packaged = *parseVersion(PackagedVersion);
  CHECK(stateOf(std::nullopt, false, packaged) == State::none);
  CHECK(stateOf(parseVersion("2.0.1"), true, packaged) == State::older);
  CHECK(stateOf(parseVersion("2.1.25156"), true, packaged) == State::current);
  CHECK(stateOf(parseVersion("2.2.26000"), true, packaged) == State::current);                    // never a downgrade
  CHECK(stateOf(std::nullopt, true, packaged) == State::current);                                 // present but unreadable: not touched
  const std::wstring msi = L"C:\\Program Files\\Multitap\\Host\\0.2.70\\bin\\winfsp\\winfsp-2.1.25156.msi";
  struct Case { const char* mode; const char* error; const char* action; bool restart; size_t installs, owned, verifies; };
  const std::vector<Case> cases{
    {"", "", "installed", false, 1, 1, 1}, {"old", "", "upgraded", false, 1, 0, 1}, {"current", "", "skipped", false, 0, 0, 1}, {"newer", "", "skipped", false, 0, 0, 1}, {"unreadable", "", "skipped", false, 0, 0, 1},
    {"reboot", "", "installed", true, 1, 1, 1}, {"install-fails", "winfsp_install_failed", "", false, 1, 0, 0}, {"busy", "winfsp_busy", "", false, 1, 0, 0}, {"verify-fails", "winfsp_load_failed", "", false, 1, 0, 1}, {"package-bad", "winfsp_package_mismatch", "", false, 0, 0, 0}};
  for (const auto& c : cases) {
    Fake fake(c.mode); const auto out = ensureInstalled(fake, msi);
    CHECK(out.error == c.error); if (!*c.error) { CHECK(std::string(out.action) == c.action && out.restart == c.restart); }
    CHECK(fake.installs == c.installs && fake.owned == c.owned && fake.verifies == c.verifies);
    if (std::string(c.mode) == "package-bad") CHECK(fake.hashes == 1);
    if (std::string(c.mode) == "current") CHECK(fake.hashes == 0);                                // an installed WinFsp is never re-verified against our MSI
  }
  { Fake current("current"); current.installedNow = false; const auto out = ensureInstalled(current, msi); CHECK(out.error.empty()); }
  // The steps Host settings is told about (settings_progress.hpp), in the order the work is done,
  // and only the ones that were really started.
  {
    using Steps = std::vector<std::string>;
    { Fake fake(""); ensureInstalled(fake, msi); CHECK(fake.steps == (Steps{"winfsp_package", "winfsp_install", "winfsp_check"})); }
    { Fake fake("old"); ensureInstalled(fake, msi); CHECK(fake.steps == (Steps{"winfsp_package", "winfsp_install", "winfsp_check"})); }
    { Fake fake("current"); ensureInstalled(fake, msi); CHECK(fake.steps.empty()); }                 // nothing is installed: no step is claimed
    { Fake fake("package-bad"); ensureInstalled(fake, msi); CHECK(fake.steps == (Steps{"winfsp_package"})); }
    { Fake fake("install-fails"); ensureInstalled(fake, msi); CHECK(fake.steps == (Steps{"winfsp_package", "winfsp_install"})); }
  }
  // Windows Installer's progress messages (INSTALLMESSAGE_PROGRESS) as a position in a total.
  {
    using Phase = MsiProgress::Phase;
    MsiProgress p; MsiProgressNotes notes; MsiProgressNote note;
    CHECK(p.phase() == Phase::none && !p.measured() && !notes.next(p, note));
    p.progress(2, 500, 0, 0); p.actionData();                         // nothing before the first reset counts
    CHECK(p.phase() == Phase::none && p.done() == 0);
    // Writing the script: Windows Installer's total is a guess, so no number is told.
    p.progress(0, 1000, 0, 1); p.progress(2, 400, 0, 0);
    CHECK(p.phase() == Phase::preparing && !p.measured());
    CHECK(notes.next(p, note) && std::string(note.step) == "winfsp_install" && note.total == -1 && note.done == -1);
    p.progress(2, 100, 0, 0); CHECK(!notes.next(p, note));           // still preparing: nothing new to tell
    // The installation itself, forward: a real count.
    p.progress(0, 2000, 0, 0);
    CHECK(p.phase() == Phase::installing && p.measured() && p.done() == 0 && p.total() == 2000);
    CHECK(notes.next(p, note) && std::string(note.step) == "winfsp_install" && note.done == 0 && note.total == 2000);
    p.progress(2, 5, 0, 0); CHECK(p.done() == 5 && !notes.next(p, note));   // under a 200th: no line
    p.progress(2, 495, 0, 0); CHECK(p.done() == 500 && notes.next(p, note) && note.done == 500 && note.total == 2000);
    // Action data moves only after an action said how much each one is worth.
    p.actionData(); CHECK(p.done() == 500);
    p.progress(1, 50, 1, 0); p.actionData(); p.actionData(); CHECK(p.done() == 600);
    p.progress(1, 50, 0, 0); p.actionData(); CHECK(p.done() == 600);
    // The total can grow; the position never passes it and never goes below zero.
    p.progress(3, 1000, 0, 0); CHECK(p.total() == 3000 && p.done() == 600);
    p.progress(2, 99999, 0, 0); CHECK(p.done() == 3000 && notes.next(p, note) && note.done == 3000 && note.total == 3000);
    // Absent fields (MSI_NULL_INTEGER) and negative ticks add nothing.
    p.progress(0, 100, 0, 0); p.progress(2, int(0x80000000), 0, 0); p.progress(2, -7, 0, 0); p.progress(3, int(0x80000000), 0, 0);
    CHECK(p.done() == 0 && p.total() == 100);
    p.progress(9, 50, 0, 0); CHECK(p.done() == 0);                    // an unknown kind is ignored
    // A rollback counts down: told as a phase, never as progress.
    p.progress(0, 800, 1, 0); p.progress(2, 300, 0, 0);
    CHECK(p.phase() == Phase::rollingBack && !p.measured() && p.done() == 500);
    CHECK(notes.next(p, note) && std::string(note.step) == "winfsp_rollback" && note.total == -1);
    p.progress(2, 300, 0, 0); CHECK(!notes.next(p, note));
    // A total of zero is not a measure.
    MsiProgress empty; empty.progress(0, 0, 0, 0); empty.progress(2, 10, 0, 0); CHECK(empty.phase() == Phase::installing && !empty.measured());
    // One installation tells at most about 200 positions however many messages arrive.
    MsiProgress many; MsiProgressNotes told; many.progress(0, 100000, 0, 0); int lines = 0;
    for (int i = 0; i < 100000; ++i) { many.progress(2, 1, 0, 0); if (told.next(many, note)) ++lines; }
    CHECK(lines >= 199 && lines <= 201 && many.done() == 100000);
  }
  // The real Windows Installer call, with a package that does not exist: Windows Installer
  // refuses it at once, nothing is installed, no step line is invented for it, and this
  // process's Windows Installer settings are what they were (the handler and the "no window"
  // level are taken back). Its log has a name of its own and is removed again.
  {
    const std::wstring logName = L"Multitap-winfsp-fixture-" + std::to_wstring(GetCurrentProcessId()) + L".log";
    wchar_t temp[MAX_PATH]{}; GetTempPathW(MAX_PATH, temp);
    std::vector<std::string> written; host::settings_progress::sink() = [&](const std::string& text) { written.push_back(text); };
    const INSTALLUILEVEL before = MsiSetInternalUI(INSTALLUILEVEL_NOCHANGE, nullptr);
    Machine machine(logName);
    const int code = machine.installMsi(std::wstring(temp) + L"multitap-no-such-package-" + std::to_wstring(GetCurrentProcessId()) + L".msi");
    CHECK(code == 2 || code == 3 || code == 1619);                     // file / path not found, or "could not be opened"
    CHECK(MsiSetInternalUI(INSTALLUILEVEL_NOCHANGE, nullptr) == before);
    INSTALLUI_HANDLER_RECORD left = nullptr;
    CHECK(MsiSetExternalUIRecord(nullptr, 0, nullptr, &left) == ERROR_SUCCESS && left == nullptr);
    CHECK(written.empty());
    host::settings_progress::sink() = nullptr;
    DeleteFileW((std::wstring(temp) + logName).c_str());
  }
  // The lines themselves (settings-progress-v1): a fixed code, a measure only when it is one.
  {
    namespace sp = host::settings_progress;
    CHECK(sp::line("winfsp_install") == R"({"progress":{"step":"winfsp_install"}})");
    CHECK(sp::line("winfsp_install", 5, 20) == R"({"progress":{"step":"winfsp_install","done":5,"total":20}})");
    CHECK(sp::line("winfsp_install", 21, 20) == R"({"progress":{"step":"winfsp_install"}})" && sp::line("winfsp_install", 0, 0) == R"({"progress":{"step":"winfsp_install"}})" && sp::line("winfsp_install", -1, 20) == R"({"progress":{"step":"winfsp_install"}})");
    for (const char* bad : {"", "Winfsp", "a b", "a\"b", "c:\\path", "0123456789012345678901234567890123456789012345678"}) CHECK(sp::line(bad).empty());
    std::vector<std::string> written; sp::sink() = [&](const std::string& text) { written.push_back(text); };
    sp::step("winfsp_package"); sp::measure("winfsp_install", 1, 2); sp::step("not a code"); sp::step(nullptr);
    CHECK(written.size() == 2 && written[0] == R"({"progress":{"step":"winfsp_package"}})" && written[1] == R"({"progress":{"step":"winfsp_install","done":1,"total":2}})");
    sp::sink() = [](const std::string&) { throw std::runtime_error("the window is gone"); };
    sp::step("winfsp_check");                                          // a sink that fails changes nothing
    sp::sink() = nullptr; sp::step("winfsp_check"); CHECK(written.size() == 2);
  }
  // The pins equal the provenance file (and so the file the build script bundles).
#ifdef MULTITAP_WINFSP_PIN
  { std::ifstream file(MULTITAP_WINFSP_PIN, std::ios::binary); std::string text((std::istreambuf_iterator<char>(file)), {}); CHECK(!text.empty());
    CHECK(text.find(std::string("\"sha256\":  \"") + MsiSha256 + "\"") != std::string::npos || text.find(std::string("\"sha256\": \"") + MsiSha256 + "\"") != std::string::npos);
    CHECK(text.find(std::string("\"name\":  \"") + multitap::payload::utf8(MsiName) + "\"") != std::string::npos || text.find(std::string("\"name\": \"") + multitap::payload::utf8(MsiName) + "\"") != std::string::npos);
    CHECK(text.find(std::string("\"version\":  \"") + PackagedVersion + "\"") != std::string::npos || text.find(std::string("\"version\": \"") + PackagedVersion + "\"") != std::string::npos);
    CHECK(text.find("\"size\":  " + std::to_string(MsiSize)) != std::string::npos || text.find("\"size\": " + std::to_string(MsiSize)) != std::string::npos);
    CHECK(text.find("{5466A3D8-3AA1-4240-B6A0-3A051940A3EC}") != std::string::npos); }
#endif
  CHECK(std::wstring(UpgradeCode) == L"{5466A3D8-3AA1-4240-B6A0-3A051940A3EC}");
}

void realWinFsp() {
  // This machine is a development PC: report, never require. The service's install check must not throw either way.
  const bool installed = fs::winfspInstalled();
  std::cout << "winfsp installed on this machine: " << (installed ? "yes" : "no") << "\n";
  const auto library = fs::winfspLibraryPath(); (void)library;
}
}

int main() {
  WSADATA data{}; WSAStartup(MAKEWORD(2, 2), &data);
  const std::vector<std::pair<const char*, void (*)()>> sections{{"rules", rules}, {"wire", wireChecks}, {"mount", mountAndSecurity}, {"security", securityDescriptor}, {"basic", basicFlow}, {"marks", marksAndTimes}, {"older-marks", olderMarksAndTimes}, {"names", trueNames}, {"sizes", sizesAndTruncation}, {"readahead", readAhead}, {"office", [] { officePatterns(0); }}, {"office-access", [] { officePatterns(FILE_READ_DATA | FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_ATTRIBUTES | DELETE); }}, {"in-use", filesInUse}, {"refused-deletions", refusedDeletions}, {"deletions-behind", deletionsLeftBehind}, {"directories", directories}, {"readonly", readOnlyShare}, {"refused-writes", refusedWrites}, {"failures", failuresAndRevocation}, {"caches", cachesAndIdentity}, {"listing-caches", listingCaches}, {"open-folders", openFolders}, {"descriptors", openDescriptorsStayCurrent}, {"open-rename", openDescendantsFollowRename}, {"bounds-flush", boundsAndVolumeFlush}, {"bridge", bridgeAndHelper}, {"append-race", concurrentAppendsKeepBothWrites}, {"mutation-window", mutationGateKeepsChunkWindowAndBoundsWait}, {"flush-write-race", flushDoesNotForgetConcurrentWrite}, {"late-mount", lateMountIsCancelled}, {"helper", helperLossAndMissingWinFsp}, {"queued-bridge", queuedBridgeCalls}, {"startup-recovery", mounterStartupAndRecovery}, {"frame-serialization", helperFramesAreSerialized}, {"queue-bounds", helperQueuesAreBounded}, {"orchestrator", orchestrator}, {"holds", holds}, {"installer", installer}, {"real", realWinFsp}};
  try { for (const auto& [name, run] : sections) { try { std::cerr << "[" << name << "]\n"; run(); } catch (const std::exception& error) { ++failures; std::cerr << "FAIL exception in " << name << ": " << error.what() << "\n"; } } }
  catch (const std::exception& error) { ++failures; std::cerr << "FAIL exception: " << error.what() << "\n"; }
  std::cout << "winfsp drive backend checks: " << checks << ", failures: " << failures << "\n";
  WSACleanup();
  return failures ? 1 : 0;
}
