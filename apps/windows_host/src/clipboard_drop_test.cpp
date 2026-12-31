// Files the PC's user lets go of over the picture (file-drop-v1), the Host's worker: what it asks the PC for, what it
// gives to the program under the place, and what it answers. The putting down itself is a stand-in here, and so are the clipboard, the
// place and the window under it: this test moves no pointer, presses no button and touches no clipboard.
// The real thing (Explorer, the desktop, other programs) is tools/probes/drop and tools/windows-desktop-qa/drops.ps1, on a throw-away machine only.
#include "clipboard_worker.hpp"
#include <shellapi.h>
#include <condition_variable>
#include <fstream>
#include <iostream>
using namespace host;
namespace {
int checks = 0;
// The last answer a check waited for, and what had been said by then: a check that fails once in a hundred runs has to tell why.
std::string lastTold;
void require(bool value, const char* reason) { ++checks; if (!value) throw std::runtime_error(reason); }
struct File { std::string path; std::string body; };
std::string number(uint64_t value) { return std::to_string(value); }
std::string readyJson(bool drop) {
  return "{\"type\":\"clipboard.ready\",\"sessionId\":\"qa-drop\",\"protocol\":\"clipboard-v1\",\"clipboardSync\":true,"
         "\"clipboardPolicy\":{\"textToRemote\":true,\"filesToRemote\":true,\"textToLocal\":true,\"filesToLocal\":true},\"limits\":{"
         "\"scaleProfile\":1,\"limitsProfile\":2,\"formatsProfile\":2,\"pullProfile\":1,\"maxOffers\":" + number(clip::maxLiveOffers) +
         ",\"chunkBytes\":" + number(clip::formatsChunkBytes) + ",\"windowUnits\":" + number(clip::SendWindow::defaultUnits) + ",\"windowBytes\":" + number(clip::SendWindow::defaultBytes) +
         ",\"maxFiles\":" + number(clip::maxEntries) + ",\"maxFileBytes\":" + number(clip::scaleBytes) + ",\"maxTotalBytes\":" + number(clip::scaleBytes) +
         ",\"maxTextBytes\":" + number(clip::maxTextBytes) + ",\"maxTextUnits\":" + number(clip::maxTextUnits) + ",\"maxEntries\":" + number(clip::maxEntries) +
         ",\"maxDepth\":" + number(clip::maxDepth) + ",\"maxPathChars\":" + number(clip::maxPathChars) + ",\"maxRichBytes\":" + number(clip::maxRichBytes) +
         ",\"onPasteProfile\":1,\"pushTextBytes\":" + number(clip::pushTextBytes) + ",\"pushImageBytes\":" + number(clip::pushImageBytes) + "}"
         ",\"clipboardPullQueue\":\"pull-queue-4-v1\",\"clipboardDeferred\":\"manifest-on-paste-v1\"" + (drop ? ",\"clipboardDrop\":\"file-drop-v1\",\"clipboardDrag\":\"file-drag-v1\"" : "") + "}";
}
// The PC behind the relay: it answers the list and the files of what was dropped, strictly in order, on a thread of its own as the pipe
// does. The relay's part: a request out of order ends the connection, and a fifth one that is open at a time is refused.
class Pc {
 public:
  std::atomic<bool> outOfOrder{false}, tooMany{false}, gate{true}; std::atomic<int> pace{0}; std::atomic<size_t> most{0};
  std::mutex m; std::condition_variable cv; std::vector<Json> packets, diagnostics; std::vector<File> files;
  std::string listFailure, expected, before; std::atomic<bool> silent{false}, late{false};
  ClipboardWorker* worker = nullptr;
  ~Pc() { { std::lock_guard lock(m); ended = true; } cv.notify_all(); if (thread.joinable()) thread.join(); }
  void output(const std::string& text) {
    const auto value = JsonParser::parse(text); std::lock_guard lock(m);
    if (value.get("type").string() == "clip.diag") diagnostics.push_back(value); else { packets.push_back(value.get("payload")); relayed(value.get("payload")); }
    cv.notify_all();
  }
  void start() { thread = std::thread([this] { serve(); }); }
  void say(const std::string& json) { worker->message(JsonParser::parse(json), 1); }
  void drop(const std::string& id, const std::string& more = ",\"x\":0.25,\"y\":0.5") { say("{\"type\":\"clipboard.drop\",\"requestId\":\"" + id + "\"" + more + "}"); }
  std::optional<Json> result(const std::string& id, std::chrono::milliseconds limit = std::chrono::seconds(8)) {
    std::optional<Json> found; std::unique_lock lock(m);
    cv.wait_for(lock, limit, [&] { for (const auto& p : packets) if (p.get("type").string() == "clipboard.drop.result" && p.get("requestId").string() == id) found = p; return found.has_value(); });
    return found;
  }
  // The first message of `type` for `id` that this side sent.
  std::optional<Json> heard(const std::string& type, const std::string& id, std::chrono::milliseconds limit = std::chrono::seconds(8)) {
    std::optional<Json> found; std::unique_lock lock(m);
    cv.wait_for(lock, limit, [&] { for (const auto& p : packets) if (!found && p.get("type").string() == type && p.get("requestId").string() == id) found = p; return found.has_value(); });
    return found;
  }
  std::string outcome(const std::string& id, std::chrono::milliseconds limit = std::chrono::seconds(8)) {
    const auto began = Clock::now(); const auto found = result(id, limit); const auto reason = found ? found->get("reason").string() : std::string();
    const auto told = !found ? std::string("nothing") : found->get("result").string() + (reason.empty() ? "" : "/" + reason);
    lastTold = id + " " + told + " after " + number(uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - began).count())) + " ms:" + story(); return told;
  }
  size_t count(const char* type) { std::lock_guard lock(m); size_t n = 0; for (const auto& p : packets) n += p.get("type").string() == type; return n; }
  // What this side has heard so far, for a check that fails.
  std::string story() { std::lock_guard lock(m); std::string text; for (const auto& p : packets) text += " " + p.get("type").string() + ":" + p.get("requestId").string(); for (const auto& d : diagnostics) text += " record " + number(uint64_t(d.get("stage").number(0))); return text; }
  // The record of a drop follows its answer.
  bool recorded(uint32_t value) { std::unique_lock lock(m); return cv.wait_for(lock, std::chrono::seconds(2), [&] { for (const auto& d : diagnostics) if (d.get("stage").number(-1) == double(value)) return true; return false; }); }
 private:
  std::deque<Json> asked; std::vector<std::string> open; uint64_t last = 0; bool ended = false; std::thread thread;
  void relayed(const Json& value) {
    const auto type = value.get("type").string(), id = value.get("requestId").string();
    if (type == "clipboard.cancel") { std::erase(open, id); std::erase_if(asked, [&](const Json& waits) { return waits.get("requestId").string() == id; }); return; }
    if (type != "clipboard.pull" && type != "clipboard.manifest") return;
    const auto at = std::strtoull(id.c_str() + 6, nullptr, 10); if (id.rfind("pullh-", 0) != 0 || at <= last) outOfOrder = true; last = at;
    if (open.size() >= 4) tooMany = true;
    open.push_back(id); most = std::max(most.load(), open.size()); asked.push_back(value);
  }
  bool wanted(const std::string& id) { std::unique_lock lock(m); cv.wait(lock, [&] { return ended || gate; }); return !ended && std::find(open.begin(), open.end(), id) != open.end(); }
  void over(const std::string& id) { std::lock_guard lock(m); std::erase(open, id); }
  void serve() {
    for (;;) {
      Json value;
      { std::unique_lock lock(m); cv.wait(lock, [&] { return ended || !asked.empty(); }); if (ended) return; value = std::move(asked.front()); asked.pop_front(); }
      const auto type = value.get("type").string(), id = value.get("requestId").string();
      if (silent) continue;
      if (type == "clipboard.manifest") {
        if (!wanted(id)) continue;
        if (!listFailure.empty()) { over(id); say("{\"type\":\"clipboard.error\",\"requestId\":\"" + id + "\",\"reason\":\"" + listFailure + "\"}"); continue; }
        uint64_t bytes = 0; std::string entries;
        for (const auto& file : files) { bytes += file.body.size(); entries += (entries.empty() ? "" : ",") + ("{\"path\":" + jsonQuote(file.path) + ",\"kind\":\"file\",\"size\":" + number(file.body.size()) + ",\"attrs\":32,\"mtime\":1700000000000}"); }
        say("{\"type\":\"clipboard.manifest.begin\",\"requestId\":\"" + id + "\",\"offerId\":" + jsonQuote(value.get("offerId").string()) + ",\"entries\":" + number(files.size()) + ",\"files\":" + number(files.size()) + ",\"bytes\":" + number(bytes) + ",\"tops\":" + number(files.size()) + ",\"skipped\":0}");
        over(id); say("{\"type\":\"clipboard.entries\",\"requestId\":\"" + id + "\",\"start\":0,\"entries\":[" + entries + "]}");
      } else if (type == "clipboard.pull") {
        const auto& body = files.at(size_t(value.get("index").number())).body; const std::vector<uint8_t> bytes(body.begin(), body.end());
        // The drop `expected` is about to ask for its list, on a busy machine late: the files of the one `before` it come slowly until then,
        // and its last one waits for it, with room for the request beside it.
        { std::unique_lock lock(m);
          if (!expected.empty()) {
            const bool final = value.get("offerId").string() == before && size_t(value.get("index").number()) + 1 == files.size();
            const bool seen = cv.wait_for(lock, std::chrono::milliseconds(final ? 6000 : 100), [&] { if (ended) return true; for (const auto& p : packets) if (p.get("type").string() == "clipboard.manifest" && p.get("offerId").string() == expected) return true; return false; });
            if (final && !seen) late = true; } }
        if (!wanted(id)) continue;
        bool cut = false;
        for (size_t at = 0; at < bytes.size(); at += clip::formatsChunkBytes) {
          if (pace) Sleep(DWORD(pace)); if (!wanted(id)) { cut = true; break; }
          const std::vector<uint8_t> piece(bytes.begin() + ptrdiff_t(at), bytes.begin() + ptrdiff_t(std::min(bytes.size(), at + clip::formatsChunkBytes)));
          say("{\"type\":\"clipboard.chunk\",\"requestId\":\"" + id + "\",\"index\":" + number(uint64_t(value.get("index").number())) + ",\"offset\":" + number(at) + ",\"data\":\"" + clipboardBase64(piece) + "\"}");
        }
        if (cut) continue;
        over(id); say("{\"type\":\"clipboard.item.end\",\"requestId\":\"" + id + "\",\"index\":" + number(uint64_t(value.get("index").number())) + ",\"sha256\":\"" + clipboardDigest(bytes) + "\"}");
      }
    }
  }
};
// What a program under the place reads from the data object.
UINT format(const wchar_t* name) { return RegisterClipboardFormatW(name); }
std::vector<std::wstring> namesOf(IDataObject* data) {
  FORMATETC f{CLIPFORMAT(format(CFSTR_FILEDESCRIPTORW)), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}; STGMEDIUM medium{}; std::vector<std::wstring> names;
  if (FAILED(data->GetData(&f, &medium))) return names;
  const auto* group = static_cast<const FILEGROUPDESCRIPTORW*>(GlobalLock(medium.hGlobal));
  for (UINT i = 0; i < group->cItems; ++i) names.push_back(group->fgd[i].cFileName);
  GlobalUnlock(medium.hGlobal); ReleaseStgMedium(&medium); return names;
}
std::string contentsOf(IDataObject* data, LONG index) {
  FORMATETC f{CLIPFORMAT(format(CFSTR_FILECONTENTS)), nullptr, DVASPECT_CONTENT, index, TYMED_ISTREAM}; STGMEDIUM medium{}; std::string body;
  if (FAILED(data->GetData(&f, &medium))) return "unreadable";
  char buffer[65536]; ULONG got = 0;
  while (SUCCEEDED(medium.pstm->Read(buffer, sizeof(buffer), &got)) && got) body.append(buffer, got);
  ReleaseStgMedium(&medium); return body;
}
std::vector<std::filesystem::path> realFilesOf(IDataObject* data) {
  FORMATETC f{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}; STGMEDIUM medium{}; std::vector<std::filesystem::path> paths;
  if (FAILED(data->GetData(&f, &medium))) return paths;
  const auto drop = static_cast<HDROP>(medium.hGlobal);
  for (UINT i = 0; i < DragQueryFileW(drop, UINT(-1), nullptr, 0); ++i) { wchar_t path[MAX_PATH * 2]{}; DragQueryFileW(drop, i, path, UINT(std::size(path))); paths.emplace_back(path); }
  ReleaseStgMedium(&medium); return paths;
}
// A program that says yes at once and reads in the background, as Explorer does: from a thread of its own, through the thread of the drop.
struct Reader {
  std::thread thread; std::vector<std::string> bodies; std::atomic<size_t> done{0};
  ~Reader() { wait(); }
  void wait() { if (thread.joinable()) thread.join(); }
  void start(IDataObject* data, std::vector<LONG> files) {
    IStream* carried = nullptr; if (FAILED(CoMarshalInterThreadInterfaceInStream(IID_IDataObject, data, &carried))) return;
    thread = std::thread([this, carried, files] {
      (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED); IDataObject* own = nullptr;
      if (SUCCEEDED(CoGetInterfaceAndReleaseStream(carried, IID_IDataObject, reinterpret_cast<void**>(&own)))) {
        for (const auto file : files) { auto body = contentsOf(own, file); bodies.push_back(std::move(body)); ++done; }
        own->Release();
      }
      CoUninitialize();
    });
  }
  bool reached(size_t count) { for (int i = 0; i < 1000 && done < count; ++i) Sleep(5); return done >= count; }
};
std::string bodyOf(const std::filesystem::path& path) { std::ifstream in(path, std::ios::binary); return {std::istreambuf_iterator<char>(in), {}}; }

struct Room {
  Pc pc; ClipboardWorkerAccess access; std::atomic<bool> explorer{true}, allowed{true}; std::atomic<int> beginsAfter{0}; std::atomic<size_t> window{0x100}, touched{0}, puts{0}; std::atomic<bool> held{false};
  std::filesystem::path root; std::unique_ptr<ClipboardWorker> worker; std::string place;
  std::function<clip::DropResult(IDataObject*, const clip::DropHooks&)> put = [](IDataObject* data, const clip::DropHooks&) { (void)namesOf(data); return clip::DropResult::taken; };
  explicit Room(const std::filesystem::path& root) : root(root) {
    const auto touch = [this] { ++touched; return DWORD(0); };
    access.read = [touch](HWND, bool, bool) { touch(); return clip::Snapshot{}; };
    access.putText = [touch](HWND, const std::wstring&, std::optional<DWORD>) { return touch(); };
    access.putFiles = [touch](HWND, const std::vector<std::filesystem::path>&, std::optional<DWORD>) { return touch(); };
    access.publishOffer = [touch](const std::shared_ptr<clip::PullOffer>&, std::optional<DWORD>) { return touch(); };
    access.offerCurrent = [](const std::shared_ptr<clip::PullOffer>&) { return false; };
    access.withdrawOffer = [touch](const std::shared_ptr<clip::PullOffer>&) { return touch(); };
    access.readFormats = [touch](HWND, const clip::ReadOptions&) { touch(); return clip::Snapshot{}; };
    access.formats = [] { return uint32_t(0); };
    access.watch.add = [](HWND) { return true; }; access.watch.remove = [](HWND) {}; access.watch.sequence = [] { return DWORD(7); }; access.watch.owner = []() -> HWND { return nullptr; };
    // A busy machine takes its time; the cases about these waits set their own.
    access.dropListWait = access.dropUseWait = std::chrono::milliseconds(6000);
    access.dropPoint = [this](double x, double y, const std::string& track) -> std::optional<POINT> { place = number(uint64_t(x * 1000)) + "," + number(uint64_t(y * 1000)) + "," + track; if (track == "9") return std::nullopt; return POINT{LONG(x * 1000), LONG(y * 1000)}; };
    access.holdPointer = [this](bool on) { held = on; };
    access.dropTarget = [this](POINT) { return ClipboardDropTarget{reinterpret_cast<HWND>(window.load()), explorer.load()}; };
    access.dropAt = [this](IDataObject* data, POINT, const clip::DropHooks& hooks) { ++puts; return put(data, hooks); };
  }
  void open(bool drop = true) {
    worker = std::make_unique<ClipboardWorker>("qa-drop", [this](const std::string& text) { pc.output(text); }, [this] { if (const int wait = beginsAfter.exchange(0)) Sleep(DWORD(wait)); return allowed.load(); }, root, access);
    pc.worker = worker.get(); pc.start(); pc.say(readyJson(drop));
  }
};
const std::vector<File> two{{"보고서 1.txt", "hello"}, {"big.bin", std::string(200000, 'x')}};

void explorerCase(const std::filesystem::path& root) {
  Room room(root); room.pc.files = two; std::vector<std::wstring> names; std::string first, second; bool offered = true;
  room.put = [&](IDataObject* data, const clip::DropHooks& hooks) {
    FORMATETC real{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}; offered = data->QueryGetData(&real) == S_OK;
    hooks.pointer(true); names = namesOf(data); first = contentsOf(data, 0); second = contentsOf(data, 1); hooks.pointer(false); return clip::DropResult::taken; };
  room.open(); room.pc.drop("drop-1");
  require(room.pc.outcome("drop-1") == "taken", "Explorer took it, and the PC was not told");
  require(names == std::vector<std::wstring>{L"보고서 1.txt", L"big.bin"} && first == two[0].body && second == two[1].body, "Explorer did not read the dropped files");
  require(!offered, "Explorer was offered real files, which it would wait for");
  require(room.place == "250,500," && !room.held, "the place of the drop");
  require(room.pc.recorded(ClipboardDiagnostic::dropTaken) && room.pc.count("clipboard.paste.waiting") >= 1, "the drop left no record or showed no progress");
  // The next one is on another output.
  room.pc.drop("drop-2", ",\"x\":1,\"y\":0,\"track\":\"1\""); require(room.pc.outcome("drop-2") == "taken" && room.place == "1000,0,1", "a drop on another output");
  room.pc.drop("drop-3", ",\"x\":1,\"y\":0,\"track\":\"9\""); require(room.pc.outcome("drop-3") == "failed/clipboard_transfer_failed", "a drop on an output that is not shown");
  room.worker.reset(); require(room.touched == 0, "a drop touched the clipboard");
}
// The marks on the data: where the files come from, and never the one that makes Explorer ask about a website or save nothing without a word.
DWORD markOf(IDataObject* data, const wchar_t* name) {
  FORMATETC f{CLIPFORMAT(format(name)), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}; STGMEDIUM medium{}; if (data->QueryGetData(&f) != S_OK || FAILED(data->GetData(&f, &medium))) return 0;
  const DWORD value = *static_cast<const DWORD*>(GlobalLock(medium.hGlobal)); GlobalUnlock(medium.hGlobal); ReleaseStgMedium(&medium); return value;
}
// Every value of the block, as current Windows reads it: value i for entry i of the list, without a look at how long the block is.
std::vector<DWORD> marksOf(IDataObject* data) {
  FORMATETC f{CLIPFORMAT(format(CFSTR_ZONEIDENTIFIER)), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}; STGMEDIUM medium{}; if (FAILED(data->GetData(&f, &medium))) return {};
  const auto* values = static_cast<const DWORD*>(GlobalLock(medium.hGlobal)); std::vector<DWORD> marks(values, values + GlobalSize(medium.hGlobal) / sizeof(DWORD)); GlobalUnlock(medium.hGlobal); ReleaseStgMedium(&medium); return marks;
}
bool listed(IDataObject* data, const wchar_t* name) {
  IEnumFORMATETC* all = nullptr; bool found = false; if (FAILED(data->EnumFormatEtc(DATADIR_GET, &all))) return false;
  FORMATETC f{}; while (all->Next(1, &f, nullptr) == S_OK) found = found || f.cfFormat == CLIPFORMAT(format(name)); all->Release(); return found;
}
void savesNothingCase(const std::filesystem::path& root) {
  Room room(root); room.pc.files = two; for (int i = 0; i < 40; ++i) room.pc.files.push_back({"file " + number(uint64_t(i)) + ".txt", "x"});
  DWORD zone = 0, website = 1; bool named = true, known = false; std::vector<DWORD> marks;
  room.put = [&](IDataObject* data, const clip::DropHooks&) { marks = marksOf(data); zone = markOf(data, CFSTR_ZONEIDENTIFIER); website = markOf(data, CFSTR_UNTRUSTEDDRAGDROP); named = listed(data, CFSTR_UNTRUSTEDDRAGDROP); known = listed(data, CFSTR_ZONEIDENTIFIER); return clip::DropResult::taken; };
  room.access.dropUseWait = std::chrono::milliseconds(150); room.open(); room.pc.drop("drop-1");
  require(room.pc.outcome("drop-1") == "failed/clipboard_transfer_failed" && room.pc.recorded(ClipboardDiagnostic::dropFailed), "Explorer said yes and saved nothing, and the PC was told it did");
  require(zone == 3 && known && !website && !named, "the marks on dropped files");
  require(marks.size() >= room.pc.files.size() && std::all_of(marks.begin(), marks.end(), [](DWORD mark) { return mark == 3; }), "a mark for every file: Explorer reads past a shorter block");
  // Explorer that begins a background copy and reads later, and another program that reads later: both took it.
  room.put = [](IDataObject* data, const clip::DropHooks&) { IDataObjectAsyncCapability* later = nullptr; if (SUCCEEDED(data->QueryInterface(IID_PPV_ARGS(&later)))) { later->StartOperation(nullptr); later->EndOperation(S_OK, nullptr, DROPEFFECT_COPY); later->Release(); } return clip::DropResult::taken; };
  room.pc.drop("drop-2"); require(room.pc.outcome("drop-2") == "taken", "a background copy that has begun");
  room.explorer = false; room.put = [](IDataObject*, const clip::DropHooks&) { return clip::DropResult::taken; };
  room.pc.drop("drop-3"); require(room.pc.outcome("drop-3") == "taken", "a program that reads later");
}
void programCase(const std::filesystem::path& root) {
  Room room(root); room.explorer = false; room.pc.files = two; std::vector<std::string> bodies; bool before = false;
  room.put = [&](IDataObject* data, const clip::DropHooks&) {
    // Many programs look at the files before they say yes: nothing may be asked of the PC any more.
    const auto asked = room.pc.count("clipboard.pull"); for (const auto& path : realFilesOf(data)) bodies.push_back(bodyOf(path)); before = asked == room.pc.count("clipboard.pull"); return clip::DropResult::taken; };
  room.open(); room.pc.drop("drop-1"); require(room.pc.outcome("drop-1") == "taken", "a program took it, and the PC was not told");
  require(bodies == std::vector<std::string>{two[0].body, two[1].body} && before, "a program did not get real files at once");
  room.put = [](IDataObject*, const clip::DropHooks&) { return clip::DropResult::refused; }; room.pc.drop("drop-2");
  require(room.pc.outcome("drop-2") == "refused" && room.pc.recorded(ClipboardDiagnostic::dropRefused), "a program that takes no files at all");
  // Too much for real files: the program is offered the virtual ones and decides itself. One that only takes real files is no place that
  // takes none: the PC says what to do instead.
  bool real = true; room.put = [&](IDataObject* data, const clip::DropHooks&) { FORMATETC f{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}; real = data->QueryGetData(&f) == S_OK; return namesOf(data).size() == 1 ? clip::DropResult::refused : clip::DropResult::failed; };
  room.pc.files = {{"large.bin", std::string(17 * 1024 * 1024, 'y')}}; room.pc.drop("drop-3");
  require(room.pc.outcome("drop-3") == "failed/unsupported_clipboard_format" && !real, "a large file for a program that only takes real ones");
  require(room.pc.recorded(ClipboardDiagnostic::dropFailed), "a drop that failed left no record");
  // Real files that do not come: the drop is not kept waiting for good.
  Room slow(root); slow.explorer = false; slow.pc.files = two; slow.pc.pace = 60; slow.access.dropFilesWait = std::chrono::milliseconds(150); slow.open(); slow.pc.drop("drop-1");
  require(slow.pc.outcome("drop-1") == "failed/clipboard_transfer_failed" && slow.puts == 0, "real files that take long held the drop up");
}
void slowListCase(const std::filesystem::path& root) {
  Room room(root); room.explorer = false; room.pc.files = two; room.pc.silent = true; room.access.dropListWait = std::chrono::milliseconds(150);
  std::vector<std::wstring> names;
  room.put = [&](IDataObject* data, const clip::DropHooks&) { room.pc.silent = false; room.pc.say("{\"type\":\"clipboard.manifest.progress\",\"requestId\":\"pullh-1\",\"entries\":1}"); names = {L"put"}; (void)data; return clip::DropResult::taken; };
  const auto began = Clock::now(); room.open(); room.pc.drop("drop-1");
  require(room.pc.outcome("drop-1") == "taken" && names.size() == 1 && Clock::now() - began < std::chrono::milliseconds(1500), "a list that takes long held the drop up");
}
void refusalCases(const std::filesystem::path& root) {
  { Room room(root); room.pc.files = two; room.put = [](IDataObject*, const clip::DropHooks&) { return clip::DropResult::refused; }; room.open(); room.pc.drop("drop-1");
    require(room.pc.outcome("drop-1") == "refused", "a place that takes nothing"); room.pc.drop("drop-2"); require(room.pc.outcome("drop-2") == "refused", "the drop after a refused one"); }
  { Room room(root); room.explorer = false; room.pc.files = two; int asked = 0; const auto target = room.access.dropTarget; room.access.dropTarget = [&](POINT at) { if (asked++) room.window = 0x200; return target(at); };
    room.open(); room.pc.drop("drop-1"); require(room.pc.outcome("drop-1") == "refused" && room.puts == 0, "another window came under the place, and it got the files"); }
  { Room room(root); room.pc.files = two; room.put = [](IDataObject*, const clip::DropHooks&) { return clip::DropResult::busy; }; room.open(); room.pc.drop("drop-1");
    require(room.pc.outcome("drop-1") == "failed/clipboard_busy", "a held mouse button"); }
  for (const bool explorer : {false, true}) { Room room(root); room.explorer = explorer; room.pc.listFailure = "clipboard_file_unavailable"; room.open(); room.pc.drop("drop-1");
    require(room.pc.outcome("drop-1") == "failed/clipboard_file_unavailable" && room.puts == 0, "the PC could not read its files"); }
  // (A drop that lands shows that the connection has begun: a machine that is busy may take a while to come to it.)
  { Room room(root); room.pc.files = two; room.open(); require(room.pc.outcome("drop-1", std::chrono::milliseconds(50)) == "nothing", "nothing was dropped yet"); room.pc.drop("drop-1"); require(room.pc.outcome("drop-1") == "taken", "the drop before the desktop is locked");
    room.allowed = false; room.pc.drop("drop-2"); require(room.pc.outcome("drop-2") == "failed/no_interactive_session" && room.puts == 1, "a locked desktop"); }
  { Room room(root); room.pc.files = two; room.open(); room.pc.say(readyJson(true).replace(readyJson(true).find("\"filesToRemote\":true"), 20, "\"filesToRemote\":false")); room.pc.drop("drop-1");
    require(room.pc.outcome("drop-1") == "failed/clipboard_policy_denied" && room.puts == 0, "files to the desktop are not allowed"); }
  // A pair without the profile, and requests that are not one.
  { Room room(root); room.pc.files = two; room.open(false); room.pc.drop("drop-1"); require(room.pc.outcome("drop-1", std::chrono::milliseconds(200)) == "nothing" && room.puts == 0, "a drop nobody agreed on"); }
  { Room room(root); room.pc.files = two; room.open(); for (const char* bad : {",\"x\":1.5,\"y\":0", ",\"x\":0", ",\"x\":0,\"y\":0,\"track\":\"12a\""}) room.pc.drop("drop-1", bad); room.pc.drop("drop-01"); room.pc.drop("copy-1");
    require(room.pc.outcome("drop-1", std::chrono::milliseconds(200)) == "nothing" && room.puts == 0, "a request that is no drop"); }
}
// The worker's own thread comes to the connection's beginning late (a busy desktop): the drop that came with it is put down, and one that
// waited too long is refused; never is there no answer.
void lateBeginningCases(const std::filesystem::path& root) {
  { Room room(root); room.pc.files = two; room.beginsAfter = 2300; room.open(); room.pc.drop("drop-1"); require(room.pc.outcome("drop-1") == "taken" && room.puts == 1, "a drop that came just before the connection began"); }
  { Room room(root); room.pc.files = two; room.beginsAfter = 400; room.access.dropReadyWait = std::chrono::milliseconds(100); room.open(); room.pc.drop("drop-1");
    require(room.pc.outcome("drop-1") == "failed/clipboard_busy" && room.puts == 0, "a drop that waited too long for the connection to begin"); }
}
void takenBackCase(const std::filesystem::path& root) {
  Room room(root); room.pc.files = two; std::atomic<bool> inside{false};
  room.put = [&](IDataObject*, const clip::DropHooks& hooks) { inside = true; const auto began = Clock::now(); while (!hooks.cancelled() && Clock::now() - began < std::chrono::seconds(5)) Sleep(5); return hooks.cancelled() ? clip::DropResult::cancelled : clip::DropResult::taken; };
  room.open(); room.pc.drop("drop-1"); while (!inside) Sleep(1);
  room.pc.say("{\"type\":\"clipboard.offer.withdraw\",\"requestId\":\"drop-1\"}");
  require(room.pc.outcome("drop-1", std::chrono::milliseconds(300)) == "nothing", "a drop taken back was answered");
  room.put = [](IDataObject* data, const clip::DropHooks&) { (void)namesOf(data); return clip::DropResult::taken; };
  for (int i = 0; i < 200 && room.pc.outcome("drop-2", std::chrono::milliseconds(10)) == "nothing"; ++i) if (!i) room.pc.drop("drop-2");
  require(room.pc.outcome("drop-2") == "taken", "the drop after one that was taken back");
}
// Explorer copies what was dropped first while more is dropped: nothing of it is lost, and the PC is asked in the order and the number the
// relay lets through.
void whileCopyingCases(const std::filesystem::path& root) {
  // Enough files that some are not asked for yet when the next drop comes: the PC has four requests at a time.
  std::vector<File> many; for (int i = 0; i < 10; ++i) many.push_back({"part " + number(uint64_t(i)) + ".bin", std::string(200000 + size_t(i), char('a' + i))});
  const auto whole = [&](const Reader& reader) { if (reader.bodies.size() != many.size()) return false; for (size_t i = 0; i < many.size(); ++i) if (reader.bodies[i] != many[i].body) return false; return true; };
  { Room room(root); room.pc.files = many; std::vector<std::unique_ptr<Reader>> readers;
    room.put = [&](IDataObject* data, const clip::DropHooks&) { readers.push_back(std::make_unique<Reader>()); readers.back()->start(data, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9}); return clip::DropResult::taken; };
    room.open(); room.pc.drop("drop-1"); require(room.pc.outcome("drop-1") == "taken", "the first of three drops");
    const auto expect = [&](const std::string& id, const std::string& before) { std::lock_guard lock(room.pc.m); room.pc.expected = id; room.pc.before = before; };
    expect("drop-2", "drop-1"); require(readers[0]->reached(1), "the first drop is not read");
    // Its list waits only for the few requests the PC has now.
    const auto landed = [&](const std::string& id, const char* what) {
      room.pc.drop(id); const auto told = room.pc.outcome(id);
      if (told != "taken" || room.pc.late) throw std::runtime_error(std::string(what) + ": " + told + (room.pc.late ? ", its list was asked for after all files of the one before" : "")); };
    landed("drop-2", "a drop while an earlier one is being copied"); expect("drop-3", "drop-2"); landed("drop-3", "a third drop while another is being copied"); expect("", ""); require(readers.size() == 3, "three drops, three copies");
    for (auto& reader : readers) reader->wait();
    require(whole(*readers[0]) && whole(*readers[1]) && whole(*readers[2]), "a file of a drop did not arrive while another was copied");
    require(!room.pc.outOfOrder && !room.pc.tooMany && room.pc.most == 4, "the PC was asked out of order or for too much at a time"); }
  // The PC is busy with a large file and does not come to the next list: said soon, nothing is put down later, and the copy goes on.
  { Room room(root); room.pc.files = {{"large.bin", std::string(400000, 'q')}}; room.access.dropListWait = std::chrono::milliseconds(1000); Reader reader;
    room.put = [&](IDataObject* data, const clip::DropHooks&) { room.pc.gate = false; reader.start(data, {0}); return clip::DropResult::taken; };
    room.open(); room.pc.drop("drop-1"); const auto before = room.pc.outcome("drop-1"); require(before == "taken", "the drop before the busy one");
    for (int i = 0; i < 400 && !room.pc.count("clipboard.pull"); ++i) Sleep(5);
    room.pc.drop("drop-2"); const auto told = room.pc.outcome("drop-2"); const size_t put = room.puts;
    { std::lock_guard lock(room.pc.m); room.pc.gate = true; } room.pc.cv.notify_all(); reader.wait();
    require(told == "failed/clipboard_busy" && put == 1, "a drop the PC did not come to");
    require(reader.bodies.size() == 1 && reader.bodies[0] == room.pc.files[0].body, "a drop that was turned away cut the copy before it"); }
  // Four that are all being read: the fifth is turned away, and none of them is cut.
  { Room room(root); room.pc.files = two; std::vector<std::unique_ptr<Reader>> readers;
    room.put = [&](IDataObject* data, const clip::DropHooks&) { readers.push_back(std::make_unique<Reader>()); readers.back()->start(data, {0}); return clip::DropResult::taken; };
    room.open(); for (int i = 1; i <= 4; ++i) { const auto id = "drop-" + number(uint64_t(i)); room.pc.drop(id); require(room.pc.outcome(id) == "taken" && readers.back()->reached(1), "four drops that are read"); }
    room.pc.drop("drop-5"); require(room.pc.outcome("drop-5") == "failed/clipboard_busy" && room.puts == 4, "a fifth drop cut one that is being read");
    for (auto& reader : readers) { reader->wait(); require(reader->bodies == std::vector<std::string>{two[0].body}, "one of the four was cut"); } }
}
// A program that never comes back from its Drop: the next drop says so, copies go on, and the session's end does not wait for it.
void stuckCase(const std::filesystem::path& root) {
  static std::atomic<bool> release{false}, left{false}; std::atomic<bool> inside{false};
  auto* room = new Room(root); room->pc.files = two;
  room->put = [&](IDataObject* data, const clip::DropHooks&) { inside = true; while (!release) Sleep(5); (void)namesOf(data); (void)contentsOf(data, 0); left = true; return clip::DropResult::taken; };
  room->open(); room->pc.drop("drop-1"); while (!inside) Sleep(1);
  room->pc.drop("drop-2"); require(room->pc.outcome("drop-2", std::chrono::seconds(1)) == "failed/clipboard_busy", "a drop while a program is still inside the one before");
  room->pc.say("{\"type\":\"clipboard.offer\",\"requestId\":\"0123456789abcdef0123456789abcdef-0000000000000001\",\"format\":\"tree\",\"deferred\":true}");
  for (int i = 0; i < 200 && !room->touched; ++i) Sleep(5);
  require(room->touched > 0, "a copy waited for the program that is stuck");
  const auto began = Clock::now(); room->worker.reset(); const auto took = Clock::now() - began;
  require(took > std::chrono::milliseconds(1500) && took < std::chrono::seconds(4), "the session's end waited for the program that is stuck");
  const auto told = room->pc.packets.size(); release = true; for (int i = 0; i < 200 && !left; ++i) Sleep(5); Sleep(100);
  require(left && room->pc.packets.size() == told, "the drop left behind spoke after its session had ended");
}
void lifeCases(const std::filesystem::path& root) {
  // The latest four are kept: a program may still be reading the third while the seventh arrives.
  Room room(root); room.pc.files = two; std::vector<IDataObject*> kept;
  room.put = [&](IDataObject* data, const clip::DropHooks&) { data->AddRef(); kept.push_back(data); (void)namesOf(data); return clip::DropResult::taken; };
  room.open(); for (int i = 1; i <= 6; ++i) { room.pc.drop("drop-" + number(uint64_t(i))); require(room.pc.outcome("drop-" + number(uint64_t(i))) == "taken", "six drops in a row"); }
  FORMATETC f{CLIPFORMAT(format(CFSTR_FILEDESCRIPTORW)), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
  require(kept.size() == 6 && FAILED(kept[0]->QueryGetData(&f)) && FAILED(kept[1]->QueryGetData(&f)) && kept[2]->QueryGetData(&f) == S_OK && kept[5]->QueryGetData(&f) == S_OK, "which drops are kept");
  // The PC's next copy does not end them; the end of the connection does.
  room.pc.say("{\"type\":\"clipboard.offer\",\"requestId\":\"0123456789abcdef0123456789abcdef-0000000000000001\",\"format\":\"tree\",\"deferred\":true}"); for (int i = 0; i < 200 && !room.touched; ++i) Sleep(5);
  require(room.touched > 0 && kept[5]->QueryGetData(&f) == S_OK, "a copy ended a drop");
  room.pc.say("{\"type\":\"clipboard.channel.closed\"}"); require(FAILED(kept[5]->QueryGetData(&f)), "a drop outlived its connection");
  for (auto* data : kept) data->Release();
}
// Files dragged out of the picture (file-drag-v1): the service names their paths, the PC hears how many there are and reads them as a
// paste reads a deferred copy, whatever the clipboard holds meanwhile.
void dragCases(const std::filesystem::path& root) {
  std::filesystem::create_directories(root / L"폴더"); const auto one = root / L"보고서.txt", inside = root / L"폴더" / L"b.bin"; std::ofstream(one, std::ios::binary) << "hello"; std::ofstream(inside, std::ios::binary) << std::string(100000, 'y');
  const auto paths = [&](const std::string& id, const std::string& result, const std::vector<std::filesystem::path>& list, bool more) {
    std::string quoted; for (const auto& path : list) quoted += (quoted.empty() ? "" : ",") + jsonQuote(utf8(path.wstring()));
    return "{\"type\":\"clipboard.grab.paths\",\"requestId\":\"" + id + "\",\"result\":\"" + result + "\",\"ms\":35,\"more\":" + (more ? "true" : "false") + ",\"paths\":[" + quoted + "]}"; };
  const auto told = [](const std::optional<Json>& value) { return value ? value->get("result").string() + "/" + value->get("reason").string() + "/" + number(uint64_t(value->get("count").number(0))) : "nothing"; };
  Room room(root / L"t"); room.open(); auto& pc = room.pc;
  // The worker takes up the ready on its own thread; a drag comes long after it.
  const auto until = GetTickCount64() + 5000; do pc.say(paths("grab-99", "none", {}, false)); while (!pc.heard("clipboard.grab.result", "grab-99", std::chrono::milliseconds(20)) && GetTickCount64() < until);
  pc.say(paths("grab-1", "files", {one}, true)); pc.say(paths("grab-1", "files", {root / L"폴더"}, false));
  const auto first = told(pc.heard("clipboard.grab.result", "grab-1")); require(first == "files//2", ("the dragged files were not told: " + first).c_str());
  require(pc.recorded(ClipboardDiagnostic::dragFound), "the dragged files left no record");
  pc.say("{\"type\":\"clipboard.grab.end\",\"requestId\":\"grab-1\",\"result\":\"dropped\"}");
  pc.say("{\"type\":\"clipboard.manifest\",\"requestId\":\"pullc-1\",\"offerId\":\"grab-1\"}");
  const auto list = pc.heard("clipboard.manifest.begin", "pullc-1"), entries = pc.heard("clipboard.entries", "pullc-1");
  require(list && list->get("offerId").string() == "grab-1" && list->get("entries").number() == 3 && list->get("files").number() == 2 && list->get("tops").number() == 2 && list->get("bytes").number() == 100005 && entries, "the list of what was dragged");
  const auto& rows = std::get<Json::Array>(entries->get("entries").value); int bin = -1, files = 0; for (const auto& row : rows) { if (row.get("path").string() == "폴더/b.bin") bin = files; files += row.get("kind").string() == "file"; }
  require(rows.size() == 3 && bin >= 0, "the folder's file is not in the list");
  pc.say("{\"type\":\"clipboard.pull\",\"requestId\":\"pullc-2\",\"offerId\":\"grab-1\",\"index\":" + number(uint64_t(bin)) + ",\"offset\":0}");
  // A reader says what it has only once it has it: an acknowledgement of a piece that was not sent yet ends the file, as it should.
  for (uint64_t at = 0, piece = 0; at < 100000; at += clip::formatsChunkBytes, ++piece) {
    for (int i = 0; i < 1600 && pc.count("clipboard.chunk") <= piece; ++i) Sleep(5);
    pc.say("{\"type\":\"clipboard.chunk.ack\",\"requestId\":\"pullc-2\",\"index\":" + number(uint64_t(bin)) + ",\"offset\":" + number(std::min<uint64_t>(100000, at + clip::formatsChunkBytes)) + "}");
  }
  const std::string body(100000, 'y'); const auto end = pc.heard("clipboard.item.end", "pullc-2");
  if (!end) if (const auto why = pc.heard("clipboard.error", "pullc-2", std::chrono::milliseconds(50))) {
    // The worker's own record names the check that ended it (clipboardCauses).
    std::string seen; { std::lock_guard lock(pc.m); for (const auto& d : pc.diagnostics) seen += " stage " + number(uint64_t(d.get("stage").number(0))) + " cause " + number(uint64_t(d.get("cause").number(0))) + ";"; }
    throw std::runtime_error("the dragged file did not go out: " + why->get("reason").string() + " after " + number(pc.count("clipboard.chunk")) + " pieces;" + seen);
  }
  require(end && end->get("sha256").string() == clipboardDigest({body.begin(), body.end()}), "the dragged file did not go out whole");
  // The drag came back into the picture, or was given up: those files are nobody's.
  int pull = 3;
  for (const std::string word : {"back", "cancelled"}) {
    const auto id = "grab-" + number(uint64_t(pull)), ask = "pullc-" + number(uint64_t(pull)); pc.say(paths(id, "files", {one}, false)); require(told(pc.heard("clipboard.grab.result", id)) == "files//1", "another drag was not told");
    pc.say("{\"type\":\"clipboard.grab.end\",\"requestId\":\"" + id + "\",\"result\":\"" + word + "\"}"); pc.say("{\"type\":\"clipboard.manifest\",\"requestId\":\"" + ask + "\",\"offerId\":\"" + id + "\"}");
    const auto refusal = pc.heard("clipboard.error", ask); require(refusal && refusal->get("reason").string() == "clipboard_offer_expired", "files that were not dropped could be read"); ++pull;
  }
  // No files in the drag, a helper that could not look, too many, and a list that began for another question.
  pc.say(paths("grab-6", "none", {}, false)); require(told(pc.heard("clipboard.grab.result", "grab-6")) == "none//0", "a drag without files");
  pc.say(paths("grab-7", "failed", {}, false)); require(told(pc.heard("clipboard.grab.result", "grab-7")) == "failed/clipboard_transfer_failed/0" && pc.recorded(ClipboardDiagnostic::dragFailed), "a helper that could not look");
  room.allowed = false; pc.say(paths("grab-8", "failed", {}, false)); require(told(pc.heard("clipboard.grab.result", "grab-8")) == "failed/no_interactive_session/0", "a locked desktop"); room.allowed = true;
  pc.say(paths("grab-9", "files", {one, one}, true)); pc.say(paths("grab-10", "files", {one}, false)); require(told(pc.heard("clipboard.grab.result", "grab-10")) == "files//1" && !pc.heard("clipboard.grab.result", "grab-9", std::chrono::milliseconds(50)), "the pages of two questions were mixed");
  const auto recorded = pc.count("clipboard.grab.result"); for (const std::string odd : {"grab-0", "drop-3", "grab-1x"}) pc.say(paths(odd, "none", {}, false)); Sleep(50); require(pc.count("clipboard.grab.result") == recorded, "an answer to a stray question");
  room.worker.reset(); require(room.touched == 0, "a drag touched the clipboard");
  // A pair that does not know it.
  Room old(root / L"o"); old.open(false); old.pc.say(paths("grab-1", "none", {}, false)); require(!old.pc.heard("clipboard.grab.result", "grab-1", std::chrono::milliseconds(100)), "a server without it heard of it");
}
}  // namespace
int main() {
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  wchar_t temporary[MAX_PATH]{}; GetTempPathW(MAX_PATH, temporary);
  const auto root = std::filesystem::path(temporary) / (L"multitap-drop-test-" + std::to_wstring(GetCurrentProcessId()));
  try {
    std::filesystem::create_directories(root);
    explorerCase(root / L"a"); savesNothingCase(root / L"i"); programCase(root / L"b"); slowListCase(root / L"c"); refusalCases(root / L"d"); lateBeginningCases(root / L"j"); takenBackCase(root / L"e"); whileCopyingCases(root / L"h"); lifeCases(root / L"f"); dragCases(root / L"drag"); stuckCase(root / L"g");
    std::error_code ignored; std::filesystem::remove_all(root, ignored);
    std::cout << "{\"kind\":\"clipboard-drop\",\"passed\":" << checks << ",\"failed\":0,\"pointerTouched\":false,\"clipboardTouched\":false}\n"; return 0;
  } catch (const std::exception& failure) {
    std::cout << "{\"kind\":\"clipboard-drop\",\"passed\":" << checks - 1 << ",\"failed\":1,\"reason\":" << jsonQuote(failure.what()) << ",\"last\":" << jsonQuote(lastTold) << "}\n";
    std::error_code ignored; std::filesystem::remove_all(root, ignored); return 1;
  }
}
