// Latency and throughput of the WinFsp drive path on loopback fakes (docs/drive-redirection.md, "WinFsp backend"): the real ShareFs
// callbacks through the real interface table, the fake WinFsp and in-memory PC of drive_winfsp_test.cpp, and a link that answers
// after a fixed round trip, carries at most eight requests at once (the relay's bound) and shares one bandwidth. Nothing is mounted.
//   MultitapHostDriveFsBench.exe        prints one JSON line per scenario and round-trip time
#define main driveFsBenchFixtureMainNotInvoked
#include "drive_winfsp_test.cpp"
#undef main
#include <timeapi.h>
#pragma comment(lib, "winmm.lib")

namespace {
// The relay and the PC as the share sees them: answers arrive rtt after the request, data also waits for the shared bandwidth.
class Link final : public Backend {
 public:
  Link(Mem& pc, std::chrono::microseconds rtt, double bytesPerSecond) : pc_(pc), rtt_(rtt), bytesPerSecond_(bytesPerSecond) {
    for (size_t i = 0; i < maxInFlight; ++i) workers_.emplace_back([this] { run(); });
  }
  bool asks = true;  // the app answers `deletable`; an older one is never asked (Requests::revision)
  ~Link() override { { std::lock_guard lock(mutex_); stop_ = true; } wake_.notify_all(); for (auto& t : workers_) t.join(); }
  std::future<Result> submit(Call call) override {
    if (call.op == Op::deletable && !asks) return readyResult("drive_unsupported");
    auto promise = std::make_shared<std::promise<Result>>(); auto future = promise->get_future();
    { std::lock_guard lock(mutex_); ++counts[int(call.op)]; queue_.push_back({std::move(call), promise, Clock::now()}); }
    wake_.notify_one(); return future;
  }
  size_t count(Op op) { std::lock_guard lock(mutex_); return counts[int(op)]; }
  size_t total() { std::lock_guard lock(mutex_); size_t n = 0; for (auto c : counts) n += c; return n; }
 private:
  struct Job { Call call; std::shared_ptr<std::promise<Result>> promise; Clock::time_point sent; };
  void run() {
    for (;;) {
      Job job; { std::unique_lock lock(mutex_); wake_.wait(lock, [this] { return stop_ || !queue_.empty(); }); if (stop_) return; job = std::move(queue_.front()); queue_.pop_front(); }
      Result result = pc_.submit(job.call).get();
      const size_t bytes = result.data.size() + job.call.data.size();
      Clock::time_point arrives;
      { std::lock_guard lock(mutex_);
        const auto start = std::max(std::max(job.sent, Clock::now()) + rtt_ / 2, linkFree_);
        linkFree_ = start + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(double(bytes) / bytesPerSecond_));
        arrives = linkFree_ + rtt_ / 2; }
      std::this_thread::sleep_until(arrives);
      job.promise->set_value(std::move(result));
    }
  }
  Mem& pc_; std::chrono::microseconds rtt_; double bytesPerSecond_;
  std::mutex mutex_; std::condition_variable wake_; std::deque<Job> queue_; bool stop_ = false; Clock::time_point linkFree_{};
  std::vector<std::thread> workers_; size_t counts[int(Op::deletable) + 1]{};
};
double msSince(Clock::time_point start) { return std::chrono::duration<double, std::milli>(Clock::now() - start).count(); }
void line(const char* scenario, int rttMs, double ms, size_t calls, double mbps = 0) {
  std::cout << "{\"scenario\":\"" << scenario << "\",\"rttMs\":" << rttMs << ",\"ms\":" << ms << ",\"backendCalls\":" << calls;
  if (mbps > 0) std::cout << ",\"MBps\":" << mbps;
  std::cout << "}\n";
}
void scenarios(int rttMs) {
  Mem pc; pc.page = 256; pc.dir("folder"); for (int i = 0; i < 500; ++i) pc.file("folder/f" + std::to_string(i) + ".txt", "x"); pc.sparse("movie.bin", 64ULL << 20);
  for (const std::string folder : {"unasked", "asked"}) { pc.dir(folder); for (int i = 0; i < 100; ++i) pc.file(folder + "/f" + std::to_string(i) + ".txt", "x"); }
  const auto fresh = [&](auto&& body) {
    Link link(pc, std::chrono::milliseconds(rttMs), 100e6); FakeFsp fsp; const auto api = fsp.api(); auto o = options(); o.callTimeout = std::chrono::seconds(60);
    fs::ShareFs share(api, link, o); std::wstring letter; if (share.mount(letter)) throw std::runtime_error("mount");
    Vol v(fsp); body(v, link); share.unmount();
  };
  // Opening one file: the lookup (GetSecurityByName), the open and the close, as CreateFile does.
  fresh([&](Vol& v, Link& link) {
    const auto start = Clock::now(); UINT32 attr = 0; PVOID c = nullptr; FSP_FSCTL_FILE_INFO info{};
    v.sec(L"\\folder\\f1.txt", &attr); v.open(L"\\folder\\f1.txt", &c, &info); v.cleanup(c, L"\\folder\\f1.txt", 0); v.close(c);
    line("open", rttMs, msSince(start), link.total());
  });
  // An Explorer folder view: list 500 files, then look up and open each one (icons, properties).
  fresh([&](Vol& v, Link& link) {
    const auto start = Clock::now(); PVOID d = nullptr; FSP_FSCTL_FILE_INFO info{};
    v.open(L"\\folder", &d, &info); const auto names = v.list(d); v.close(d);
    for (const auto& name : names) {
      if (name == L"." || name == L"..") continue;
      const auto path = L"\\folder\\" + name; UINT32 attr = 0; PVOID c = nullptr;
      v.sec(path.c_str(), &attr); v.open(path.c_str(), &c, &info); v.close(c);
    }
    line("folder-500", rttMs, msSince(start), link.total());
    // The same folder listed again at once (another window, a refresh).
    const size_t before = link.total(); const auto again = Clock::now();
    v.open(L"\\folder", &d, &info); (void)v.list(d); v.close(d);
    line("relist-500", rttMs, msSince(again), link.total() - before);
  });
  // 100 files of a folder deleted one after the other, as Explorer does: with an app that is not asked first, and with one that is.
  for (const bool asks : {false, true}) fresh([&](Vol& v, Link& link) {
    link.asks = asks; const std::wstring folder = asks ? L"\\asked" : L"\\unasked"; PVOID d = nullptr; FSP_FSCTL_FILE_INFO info{};
    v.open(folder.c_str(), &d, &info); const auto names = v.list(d); v.close(d);
    const auto start = Clock::now(); const size_t before = link.total();
    for (const auto& name : names) {
      if (name == L"." || name == L"..") continue;
      auto path = folder + L"\\" + name; UINT32 attr = 0; PVOID c = nullptr;
      v.sec(path.c_str(), &attr); v.open(path.c_str(), &c, &info);
      if (v.t->SetDelete(v.fs, c, path.data(), TRUE)) throw std::runtime_error("SetDelete");
      v.cleanup(c, path.c_str(), FspCleanupDelete); v.close(c);
    }
    line(asks ? "delete-100-asked" : "delete-100", rttMs, msSince(start), link.total() - before);
  });
  // One open as Windows asks for it: the lookup, then the open with what the program wants to do.
  const auto open = [](Vol& v, const std::wstring& path, UINT32 access) {
    UINT32 attr = 0; PVOID c = nullptr; FSP_FSCTL_FILE_INFO info{}; v.sec(path.c_str(), &attr);
    if (v.answered([&](FSP_FSCTL_FILE_INFO* i) { return v.t->Open(v.fs, const_cast<PWSTR>(path.c_str()), 0, access, &c, i); }, &info)) throw std::runtime_error("open");
    return c;
  };
  const auto make = [](Vol& v, const std::wstring& path, const std::string& bytes) {
    UINT32 attr = 0; PVOID c = nullptr; FSP_FSCTL_FILE_INFO info{}; v.sec(path.c_str(), &attr); if (v.create(path.c_str(), false, &c, &info)) throw std::runtime_error("create");
    for (size_t at = 0; at < bytes.size(); at += 65536) if (v.write(c, bytes.substr(at, 65536), at, &info)) throw std::runtime_error("write");
    return c;
  };
  const auto done = [](Vol& v, PVOID c, const std::wstring& path, ULONG flags = 0) { v.cleanup(c, path.c_str(), flags); v.close(c); };
  const UINT32 reads = FILE_READ_DATA | FILE_READ_ATTRIBUTES, writes = reads | FILE_WRITE_DATA | FILE_APPEND_DATA;
  // 100 small files read one after the other.
  fresh([&](Vol& v, Link& link) {
    const auto start = Clock::now(); std::string out;
    for (int i = 0; i < 100; ++i) { const auto path = L"\\folder\\f" + std::to_wstring(i) + L".txt"; PVOID c = open(v, path, reads); if (v.read(c, out, 0, 4096)) throw std::runtime_error("read"); done(v, c, path); }
    line("read-100-small", rttMs, msSince(start), link.total());
  });
  // A document of 300 KB saved as Word does it (a new file beside it, the old one put aside, the new one takes its name, the old one
  // goes), and by an editor that writes into the file itself.
  const std::string document(300 * 1000, 'd');
  fresh([&](Vol& v, Link& link) {
    pc.file("report.docx", "old"); std::wstring doc = L"\\report.docx", next = L"\\~WRD0001.tmp", aside = L"\\~WRL0001.tmp"; const auto start = Clock::now();
    done(v, make(v, next, document), next);
    PVOID c = open(v, doc, reads | DELETE); if (v.t->Rename(v.fs, c, doc.data(), aside.data(), FALSE)) throw std::runtime_error("rename"); done(v, c, aside);
    c = open(v, next, reads | DELETE); if (v.t->Rename(v.fs, c, next.data(), doc.data(), FALSE)) throw std::runtime_error("rename"); done(v, c, doc);
    c = open(v, aside, reads | DELETE); if (v.t->SetDelete(v.fs, c, aside.data(), TRUE)) throw std::runtime_error("SetDelete"); done(v, c, aside, FspCleanupDelete);
    line("save-word", rttMs, msSince(start), link.total());
  });
  fresh([&](Vol& v, Link& link) {
    pc.file("notes.txt", "old"); const std::wstring path = L"\\notes.txt"; const auto start = Clock::now(); FSP_FSCTL_FILE_INFO info{};
    PVOID c = open(v, path, writes); if (v.t->Overwrite(v.fs, c, FILE_ATTRIBUTE_ARCHIVE, FALSE, 0, &info)) throw std::runtime_error("overwrite");
    for (size_t at = 0; at < document.size(); at += 65536) if (v.write(c, document.substr(at, 65536), at, &info)) throw std::runtime_error("write");
    done(v, c, path);
    line("save-in-place", rttMs, msSince(start), link.total());
  });
  // 100 files of 20 KB copied into a folder: each is made, written and given its time.
  fresh([&](Vol& v, Link& link) {
    pc.dir("copied"); const std::string bytes(20000, 'c'); const auto start = Clock::now(); FSP_FSCTL_FILE_INFO info{};
    for (int i = 0; i < 100; ++i) {
      const auto path = L"\\copied\\f" + std::to_wstring(i) + L".jpg"; PVOID c = make(v, path, bytes);
      if (v.t->SetBasicInfo(v.fs, c, INVALID_FILE_ATTRIBUTES, 0, 0, fs::toFileTime(1700000000000) + 1234, 0, &info)) throw std::runtime_error("SetBasicInfo"); done(v, c, path);
    }
    line("copy-100", rttMs, msSince(start), link.total());
  });
  // Sequential reads of a 64 MiB file, as an application (64 KiB) and as a copy (1 MiB) reads it.
  for (const ULONG size : {ULONG(64 << 10), ULONG(1 << 20)}) fresh([&](Vol& v, Link& link) {
    PVOID c = nullptr; FSP_FSCTL_FILE_INFO info{}; v.open(L"\\movie.bin", &c, &info); std::string out;
    const auto start = Clock::now(); uint64_t total = 0;
    for (uint64_t at = 0; at < (64ULL << 20); at += size) { if (v.read(c, out, at, size)) throw std::runtime_error("read"); total += out.size(); }
    const double ms = msSince(start); v.close(c);
    line(size == (64 << 10) ? "read-64k" : "read-1m", rttMs, ms, link.count(Op::read), double(total) / 1e3 / ms);
  });
}
}

int wmain() {
  // 1 ms sleeps for the link's round trips (this process only, Windows 10 2004 and later), not the default 15.6 ms tick.
  timeBeginPeriod(1);
  try { for (const int rtt : {1, 10, 30}) scenarios(rtt); timeEndPeriod(1); return 0; }
  catch (const std::exception& error) { std::cerr << error.what() << '\n'; timeEndPeriod(1); return 1; }
}
