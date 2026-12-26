// file-drag-v1 on the Host (drag_files.hpp): the frames of the helper, the pages for the worker and the questions of a stream, in
// memory. `live`: the helper itself, with real drags of the mouse on this desktop. It moves the pointer and presses its button: only
// for a machine made for tests (MULTITAP_THROWAWAY_MACHINE=yes).
#include "drag_files_native.hpp"
#include <shlobj.h>
#include <cstring>
#include <fstream>
#include <iostream>
#include <wrl/client.h>

using namespace host;
using namespace host::dragfiles;
using Microsoft::WRL::ComPtr;
namespace {
int checks = 0;
void require(bool condition, const std::string& what) { ++checks; if (!condition) throw std::runtime_error(what); }
bool refused(const std::string& bytes) { auto copy = bytes; try { (void)takeAnswer(copy); return false; } catch (const std::exception&) { return true; } }

void frames() {
  Answer files; files.kind = Answer::Kind::files; files.paths = {"C:\\a b\\one.txt", utf8(L"C:\\\xD55C\xAE00\\\xD3F4\xB354")};
  auto bytes = answerFrame(7, files) + answerFrame(8, Answer{Answer::Kind::none, {}}) + answerFrame(9, Answer{});
  for (size_t cut = 0; cut < answerFrame(7, files).size(); ++cut) { auto part = bytes.substr(0, cut); require(!takeAnswer(part) && part.size() == cut, "a part of a frame was taken"); }
  auto first = takeAnswer(bytes); require(first && first->first == 7 && first->second.kind == Answer::Kind::files && first->second.paths == files.paths, "the paths did not come through");
  auto second = takeAnswer(bytes); require(second && second->first == 8 && second->second.kind == Answer::Kind::none && second->second.paths.empty(), "no drag did not come through");
  auto third = takeAnswer(bytes); require(third && third->first == 9 && third->second.kind == Answer::Kind::failed && bytes.empty(), "a failure did not come through");
  for (const std::string bad : {"q 1 0\n", "f 1 0\n", "n 1 3\nabc", "f 1 3\nabc", "f x 3\nab\0", "f 1 99999999999\n", "hello\n", "f1 3\n", "123456789012345678901234567890123"}) require(refused(bad), "a stray frame was taken: " + bad);
  require(refused(std::string("f 1 2\n\0\0", 8)), "an empty path was taken");
  Answer large; large.kind = Answer::Kind::files; large.paths.assign(300, std::string(30000, 'x'));
  auto over = answerFrame(1, large); const auto taken = takeAnswer(over); require(taken && taken->second.kind == Answer::Kind::failed, "an answer over the bound was written");
  require(questionLine(12) == "g 12\n", "the question changed");
}
void pages() {
  const auto parse = [](const std::string& page) { return JsonParser::parse(page); };
  Answer many; many.kind = Answer::Kind::files; for (int n = 0; n < 900; ++n) many.paths.push_back("C:\\folder \"with\" names\\" + std::to_string(n) + std::string(60, 'n') + ".txt");
  const auto sent = pathPages("grab-3", many, 41); std::vector<std::string> back;
  require(sent.size() > 2, "a long list went out in one piece");
  for (size_t at = 0; at < sent.size(); ++at) {
    const auto page = parse(sent[at]); require(sent[at].size() < 60000, "a page is larger than the worker's pipe takes");
    require(page.get("type").string() == "clipboard.grab.paths" && page.get("requestId").string() == "grab-3" && page.get("result").string() == "files" && page.get("ms").number() == 41 && page.get("more").boolean() == (at + 1 < sent.size()), "a page says something else");
    for (const auto& path : std::get<Json::Array>(page.get("paths").value)) back.push_back(path.string());
  }
  require(back == many.paths, "the pages do not hold the list");
  for (const auto& [kind, word] : {std::pair{Answer::Kind::none, "none"}, std::pair{Answer::Kind::failed, "failed"}}) {
    const auto single = pathPages("grab-1", Answer{kind, {}}, 0); require(single.size() == 1 && parse(single[0]).get("result").string() == word && std::get<Json::Array>(parse(single[0]).get("paths").value).empty() && !parse(single[0]).get("more").boolean(), "an answer without files changed");
  }
  Answer monster; monster.kind = Answer::Kind::files; monster.paths = {std::string(60001, 'x')};
  const auto refusedPages = pathPages("grab-1", monster, 0); require(refusedPages.size() == 1 && parse(refusedPages[0]).get("result").string() == "failed", "a path no message holds was sent");
}
struct Fake {
  std::mutex mutex; std::optional<DWORD> session = 2; int starts = 0, alive = 0; bool failStart = false; std::vector<std::string> lines; std::vector<uint32_t> timeouts;
  std::deque<std::optional<Answer>> answers; std::function<void()> during;
  struct FakeChannel final : Channel {
    Fake& f; explicit FakeChannel(Fake& value) : f(value) { std::lock_guard lock(f.mutex); ++f.alive; }
    ~FakeChannel() override { std::lock_guard lock(f.mutex); --f.alive; }
    bool say(const std::string& line) override { std::lock_guard lock(f.mutex); f.lines.push_back(line); return true; }
    std::optional<Answer> answer(uint32_t, uint32_t timeout) override {
      std::function<void()> meanwhile; { std::lock_guard lock(f.mutex); f.timeouts.push_back(timeout); meanwhile = f.during; } if (meanwhile) meanwhile();
      std::lock_guard lock(f.mutex); if (f.answers.empty()) return std::nullopt; auto value = std::move(f.answers.front()); f.answers.pop_front(); return value;
    }
  };
  Access access() { return {[this] { std::lock_guard lock(mutex); return session; }, [this](DWORD) -> std::unique_ptr<Channel> { { std::lock_guard lock(mutex); ++starts; if (failStart) throw std::runtime_error("no"); } return std::make_unique<FakeChannel>(*this); }}; }
  template <class Value> Value read(Value Fake::*member) { std::lock_guard lock(mutex); return this->*member; }
};
struct Heard { std::mutex mutex; std::condition_variable wake; std::vector<Answer> answers;
  Files::Reply reply() { return [this](const Answer& answer, uint32_t) { std::lock_guard lock(mutex); answers.push_back(answer); wake.notify_all(); }; }
  bool count(size_t wanted, int ms = 3000) { std::unique_lock lock(mutex); return wake.wait_for(lock, std::chrono::milliseconds(ms), [&] { return answers.size() >= wanted; }); } };
bool until(const std::function<bool()>& what, int ms = 3000) { for (int n = 0; n < ms / 5; ++n) { if (what()) return true; Sleep(5); } return what(); }
Answer some(const std::string& path) { Answer answer; answer.kind = Answer::Kind::files; answer.paths = {path}; return answer; }

void questions() {
  Fake fake; Heard heard; Files files(fake.access());
  files.end(); files.close(); Sleep(30); require(fake.read(&Fake::starts) == 0, "a helper was started for nothing");
  files.prepare(); require(until([&] { return fake.read(&Fake::alive) == 1; }), "no helper before the first question");
  { std::lock_guard lock(fake.mutex); fake.answers = {some("C:\\one"), Answer{Answer::Kind::none, {}}}; }
  files.ask(heard.reply()); require(heard.count(1) && heard.answers[0].kind == Answer::Kind::files && heard.answers[0].paths == std::vector<std::string>{"C:\\one"}, "the first answer did not come");
  files.ask(heard.reply()); require(heard.count(2) && heard.answers[1].kind == Answer::Kind::none, "the second answer did not come");
  require(fake.read(&Fake::starts) == 1 && fake.read(&Fake::timeouts) == std::vector<uint32_t>{firstAnswerMs, answerMs}, "one helper answers them all, the first time with more patience");
  files.end(); require(until([&] { const auto lines = fake.read(&Fake::lines); return !lines.empty() && lines.back() == endLine; }), "the window is not taken away");
  // The helper ended meanwhile: another one is started and asked the same.
  { std::lock_guard lock(fake.mutex); fake.answers = {std::nullopt, some("C:\\two")}; }
  files.ask(heard.reply()); require(heard.count(3) && heard.answers[2].paths == std::vector<std::string>{"C:\\two"} && fake.read(&Fake::starts) == 2 && fake.read(&Fake::alive) == 1, "a helper that ended was not replaced");
  // One that never answers is not asked for ever.
  files.ask(heard.reply()); require(heard.count(4) && heard.answers[3].kind == Answer::Kind::failed && fake.read(&Fake::starts) == 3, "a silent helper");
  // A lock or another user in between: what was read is not told.
  { std::lock_guard lock(fake.mutex); fake.answers = {some("C:\\secret")}; fake.during = [&] { std::lock_guard inner(fake.mutex); fake.session.reset(); }; }
  files.ask(heard.reply()); require(heard.count(5) && heard.answers[4].kind == Answer::Kind::failed && heard.answers[4].paths.empty() && fake.read(&Fake::alive) == 0, "the files of a session that locked were told");
  { std::lock_guard lock(fake.mutex); fake.during = {}; fake.answers = {some("C:\\never")}; }
  files.ask(heard.reply()); require(heard.count(6) && heard.answers[5].kind == Answer::Kind::failed, "a question without a session was answered");
  { std::lock_guard lock(fake.mutex); fake.session = 2; fake.failStart = true; fake.answers.clear(); }
  files.ask(heard.reply()); require(heard.count(7) && heard.answers[6].kind == Answer::Kind::failed, "a helper that does not start");
  // Two questions at once: only the newer one is asked.
  HANDLE gate = CreateEventW(nullptr, TRUE, FALSE, nullptr); std::atomic<int> waiting{0};
  { std::lock_guard lock(fake.mutex); fake.failStart = false; fake.answers = {some("C:\\a"), some("C:\\c")}; fake.lines.clear(); fake.during = [&] { ++waiting; WaitForSingleObject(gate, 3000); }; }
  files.ask(heard.reply()); require(until([&] { return waiting == 1; }), "the question is not under way");
  files.ask(heard.reply()); files.ask(heard.reply()); SetEvent(gate);
  require(heard.count(9) && heard.answers[8].paths == std::vector<std::string>{"C:\\c"}, "the newest question was not answered"); Sleep(60);
  require(heard.answers.size() == 9 && fake.read(&Fake::lines).size() == 2, "a question nobody waits for was asked");
  // However many wait while a slow one is under way (a hand that goes in and out), the last end is said and the end of the stream heard.
  const auto pile = [&](int first) {
    ResetEvent(gate); waiting = 0; { std::lock_guard lock(fake.mutex); fake.answers = {some("C:\\d"), some("C:\\e")}; fake.lines.clear(); }
    files.ask(heard.reply()); require(until([&] { return waiting == 1; }), "the question is not under way, time " + std::to_string(first));
    for (int n = 0; n < 40; ++n) { files.end(); files.ask(heard.reply()); files.end(); files.end(); }
  };
  pile(1); SetEvent(gate); require(heard.count(11) && heard.answers[10].paths == std::vector<std::string>{"C:\\e"}, "the newest of many was not answered");
  require(until([&] { return fake.read(&Fake::lines).size() == 3; }) && fake.read(&Fake::lines).back() == endLine, "the last end of many was not said"); Sleep(30); require(heard.answers.size() == 11 && fake.read(&Fake::lines).size() == 3, "what was overtaken was said");
  pile(2); files.close(); SetEvent(gate); require(heard.count(12) && until([&] { return fake.read(&Fake::alive) == 0; }), "the helper outlives a stream that ended behind many questions"); Sleep(30);
  require(heard.answers.size() == 12 && fake.read(&Fake::lines).size() == 1, "something was said after the end of the stream"); CloseHandle(gate); files.prepare(); require(until([&] { return fake.read(&Fake::alive) == 1; }), "no helper for the next stream");
  files.close(); require(until([&] { return fake.read(&Fake::alive) == 0; }), "the helper outlives the stream");
  files.stop(); files.ask(heard.reply()); files.prepare(); Sleep(30); require(heard.answers.size() == 12 && fake.read(&Fake::alive) == 0, "a question after the end");
}

// ---- live ---------------------------------------------------------------------------------------------------------------------
void button(bool down) { INPUT input{}; input.type = INPUT_MOUSE; input.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP; SendInput(1, &input, sizeof(input)); }
bool shown(POINT at) { wchar_t name[64]{}; const HWND under = WindowFromPoint(at); return under && GetClassNameW(under, name, 64) && std::wstring(name) == L"Multitap.DragFiles.v1"; }
bool shownAtPointer() { POINT at{}; GetCursorPos(&at); return shown(at); }
struct Helper {
  HANDLE process = nullptr, in = nullptr, out = nullptr; std::string bytes;
  Helper() {
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE}; HANDLE childIn = nullptr, childOut = nullptr;
    CreatePipe(&childIn, &in, &inherit, 0); CreatePipe(&out, &childOut, &inherit, 0); SetHandleInformation(in, HANDLE_FLAG_INHERIT, 0); SetHandleInformation(out, HANDLE_FLAG_INHERIT, 0);
    wchar_t path[MAX_PATH]{}; GetModuleFileNameW(nullptr, path, MAX_PATH); std::wstring line = L"\"" + std::wstring(path) + L"\" helper";
    STARTUPINFOW start{sizeof(start)}; start.dwFlags = STARTF_USESTDHANDLES; start.hStdInput = childIn; start.hStdOutput = childOut; start.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION info{}; require(CreateProcessW(path, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &start, &info), "the helper does not start");
    process = info.hProcess; CloseHandle(info.hThread); CloseHandle(childIn); CloseHandle(childOut);
  }
  ~Helper() { CloseHandle(in); if (WaitForSingleObject(process, 3000) != WAIT_OBJECT_0) TerminateProcess(process, 1); CloseHandle(process); CloseHandle(out); }
  void say(const std::string& line) { DWORD written = 0; WriteFile(in, line.data(), DWORD(line.size()), &written, nullptr); }
  std::optional<Answer> ask(uint32_t number, uint64_t& ms, bool send = true) {
    const auto began = GetTickCount64(); if (send) say(questionLine(number));
    while (GetTickCount64() - began < 5000) {
      if (auto taken = takeAnswer(bytes)) if (taken->first == number) { ms = GetTickCount64() - began; return std::move(taken->second); }
      DWORD available = 0; if (!PeekNamedPipe(out, nullptr, 0, nullptr, &available, nullptr)) return std::nullopt;
      if (!available) { Sleep(2); continue; }
      std::string part(available, 0); DWORD count = 0; if (!ReadFile(out, part.data(), available, &count, nullptr)) return std::nullopt; bytes.append(part, 0, count);
    }
    return std::nullopt;
  }
};
class DragSource final : public IDropSource {
 public:
  STDMETHODIMP QueryInterface(REFIID id, void** out) override { if (id == __uuidof(IUnknown) || id == __uuidof(IDropSource)) { *out = static_cast<IDropSource*>(this); return S_OK; } *out = nullptr; return E_NOINTERFACE; }
  STDMETHODIMP_(ULONG) AddRef() override { return 2; }
  STDMETHODIMP_(ULONG) Release() override { return 1; }
  STDMETHODIMP QueryContinueDrag(BOOL escape, DWORD keys) override { return escape ? DRAGDROP_S_CANCEL : keys & MK_LBUTTON ? S_OK : DRAGDROP_S_DROP; }
  STDMETHODIMP GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }
};
// A window that takes anything dropped on it.
class Taker final : public IDropTarget {
 public:
  std::atomic<int> entered{0}, dropped{0};
  STDMETHODIMP QueryInterface(REFIID id, void** out) override { if (id == __uuidof(IUnknown) || id == __uuidof(IDropTarget)) { *out = static_cast<IDropTarget*>(this); return S_OK; } *out = nullptr; return E_NOINTERFACE; }
  STDMETHODIMP_(ULONG) AddRef() override { return 2; }
  STDMETHODIMP_(ULONG) Release() override { return 1; }
  STDMETHODIMP DragEnter(IDataObject*, DWORD, POINTL, DWORD* effect) override { ++entered; *effect = DROPEFFECT_COPY; return S_OK; }
  STDMETHODIMP DragOver(DWORD, POINTL, DWORD* effect) override { *effect = DROPEFFECT_COPY; return S_OK; }
  STDMETHODIMP DragLeave() override { return S_OK; }
  STDMETHODIMP Drop(IDataObject*, DWORD, POINTL, DWORD* effect) override { ++dropped; *effect = DROPEFFECT_COPY; return S_OK; }
};
ComPtr<IDataObject> filesObject(const std::vector<std::filesystem::path>& paths) {
  std::vector<PIDLIST_ABSOLUTE> items; for (const auto& path : paths) { PIDLIST_ABSOLUTE item = nullptr; if (SUCCEEDED(SHParseDisplayName(path.c_str(), nullptr, &item, 0, nullptr))) items.push_back(item); }
  ComPtr<IShellItemArray> array; ComPtr<IDataObject> data;
  if (SUCCEEDED(SHCreateShellItemArrayFromIDLists(UINT(items.size()), const_cast<LPCITEMIDLIST*>(items.data()), &array))) array->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data));
  for (auto* item : items) CoTaskMemFree(item);
  return data;
}
ComPtr<IDataObject> textObject() {
  ComPtr<IDataObject> data; SHCreateDataObject(nullptr, 0, nullptr, nullptr, IID_PPV_ARGS(&data)); if (!data) return data;
  const wchar_t text[] = L"dragged words"; HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, sizeof(text)); std::memcpy(GlobalLock(memory), text, sizeof(text)); GlobalUnlock(memory);
  FORMATETC format{CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}; STGMEDIUM medium{}; medium.tymed = TYMED_HGLOBAL; medium.hGlobal = memory; data->SetData(&format, &medium, TRUE); return data;
}
// A window of 240 by 240 at 300,300: a press in it drags `data` (or only holds the mouse when there is none), as a program would. Its
// lower half takes drops. `steps` runs on another thread while the button is held.
struct Stage {
  ComPtr<IDataObject> data; Taker taker; HRESULT result = E_FAIL; DWORD effect = 99; bool pressed = false, over = false; HWND window = nullptr, target = nullptr;
  static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* self = reinterpret_cast<Stage*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (self && message == WM_LBUTTONDOWN && window == self->window) {
      self->pressed = true;
      if (self->data) { DragSource source; self->effect = 0; self->result = DoDragDrop(self->data.Get(), &source, DROPEFFECT_COPY | DROPEFFECT_MOVE, &self->effect); self->over = true; } else SetCapture(window);
      return 0;
    }
    if (self && message == WM_LBUTTONUP) { ReleaseCapture(); self->over = true; return 0; }
    return DefWindowProcW(window, message, wparam, lparam);
  }
  void run(const std::function<void()>& steps) {
    static const ATOM type = [] { WNDCLASSW value{}; value.lpfnWndProc = procedure; value.hInstance = GetModuleHandleW(nullptr); value.lpszClassName = L"Multitap.DragStage"; value.hbrBackground = HBRUSH(COLOR_WINDOW + 1); value.hCursor = LoadCursorW(nullptr, IDC_ARROW); return RegisterClassW(&value); }();
    require(type != 0, "no window class");
    window = CreateWindowExW(WS_EX_TOPMOST, L"Multitap.DragStage", L"stage", WS_POPUP | WS_VISIBLE, 300, 300, 240, 120, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    target = CreateWindowExW(WS_EX_TOPMOST, L"Multitap.DragStage", L"target", WS_POPUP | WS_VISIBLE, 300, 420, 240, 120, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetWindowLongPtrW(window, GWLP_USERDATA, LONG_PTR(this)); SetWindowLongPtrW(target, GWLP_USERDATA, LONG_PTR(this)); RegisterDragDrop(target, &taker);
    SetCursorPos(400, 340); std::exception_ptr failure;
    std::thread hand([&] {
      try { Sleep(200); button(true); if (!until([&] { return pressed; }, 3000)) { POINT at{}; GetCursorPos(&at); wchar_t name[64]{}; GetClassNameW(WindowFromPoint(at), name, 64); std::cout << "the pointer is at " << at.x << "," << at.y << " over " << utf8(name) << "\n"; require(false, "the press did not arrive"); } SetCursorPos(410, 480); Sleep(200); steps(); } catch (...) { failure = std::current_exception(); }
      button(false);
    });
    const auto began = GetTickCount64(); MSG message{};
    while (!over && GetTickCount64() - began < 20000) { MsgWaitForMultipleObjectsEx(0, nullptr, 20, QS_ALLINPUT, MWMO_INPUTAVAILABLE); while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&message); DispatchMessageW(&message); } }
    hand.join(); for (int n = 0; n < 10; ++n) { Sleep(10); while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&message); DispatchMessageW(&message); } }
    RevokeDragDrop(target); DestroyWindow(window); DestroyWindow(target);
    if (failure) std::rethrow_exception(failure);
    require(over, "the drag did not end");
  }
};
void live() {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  require(SUCCEEDED(OleInitialize(nullptr)), "OLE");
  // The shell names a file by its long name; the folder for temporary files may be given by a short one.
  auto folder = std::filesystem::temp_directory_path() / L"multitap-drag-files"; std::filesystem::remove_all(folder); std::filesystem::create_directories(folder / L"\xD3F4\xB354"); folder = std::filesystem::canonical(folder);
  const std::vector<std::filesystem::path> paths{folder / L"one.txt", folder / L"\xD3F4\xB354"}; std::ofstream(paths[0]) << "one";
  Helper helper; uint64_t ms = 0;
  {
    Stage stage; stage.data = filesObject(paths); require(stage.data != nullptr, "no data object of the files");
    stage.run([&] {
      require(stage.taker.entered == 1, "the drag did not reach the window under it");
      const auto answer = helper.ask(1, ms); require(answer && answer->kind == Answer::Kind::files, "the dragged files were not found");
      std::vector<std::wstring> names; for (const auto& path : answer->paths) names.push_back(wide(path));
      if (names != std::vector<std::wstring>{paths[0].wstring(), paths[1].wstring()}) for (const auto& name : names) std::cout << "named: " << utf8(name) << "\n";
      require(names == std::vector<std::wstring>{paths[0].wstring(), paths[1].wstring()}, "other files were named");
      std::cout << "files named after " << ms << " ms, the pointer at rest\n";
      require(shownAtPointer(), "the window does not stand under the pointer");
      SetCursorPos(500, 460); require(until([] { return shownAtPointer(); }, 500), "the window does not follow the pointer"); Sleep(300); require(shownAtPointer(), "the window left a drag that goes on");
    });
    require(stage.result == DRAGDROP_S_DROP && stage.effect == DROPEFFECT_NONE && stage.taker.dropped == 0, "a button let go of over the window dropped the files here");
    require(until([] { return !shownAtPointer(); }, 500), "the window stayed after the drag");
  }
  {  // The pointer came back into the PC's window: the drag goes on here.
    Stage stage; stage.data = filesObject(paths);
    stage.run([&] { const auto answer = helper.ask(2, ms); require(answer && answer->kind == Answer::Kind::files, "the second drag was not found"); helper.say(endLine); require(until([] { return !shownAtPointer(); }, 500), "the window did not go"); SetCursorPos(420, 470); Sleep(150); });
    require(stage.result == DRAGDROP_S_DROP && stage.effect == DROPEFFECT_COPY && stage.taker.dropped == 1, "a drag that went on could not be dropped here");
  }
  {  // Words, not files: the drag never knew.
    Stage stage; stage.data = textObject(); require(stage.data != nullptr, "no data object of the words");
    stage.run([&] { const auto answer = helper.ask(3, ms); require(answer && answer->kind == Answer::Kind::none, "words were taken for files"); std::cout << "words told after " << ms << " ms\n"; require(until([] { return !shownAtPointer(); }, 300), "the window stayed for words"); SetCursorPos(420, 470); Sleep(150); });
    require(stage.effect == DROPEFFECT_COPY && stage.taker.dropped == 1, "words could not be dropped any more");
  }
  {  // A held button without a drag (a selection, a window being moved).
    Stage stage;
    stage.run([&] { const auto answer = helper.ask(4, ms); require(answer && answer->kind == Answer::Kind::none && ms >= dragMs && ms < dragMs + 400, "a held button was taken for a drag"); require(until([] { return !shownAtPointer(); }, 300), "the window stayed without a drag"); });
  }
  {  // Files that are not there (a program that makes them when they are dropped).
    const auto gone = folder / L"gone.txt"; std::ofstream(gone) << "x"; Stage stage; stage.data = filesObject({gone}); std::filesystem::remove(gone);
    stage.run([&] { const auto answer = helper.ask(5, ms); require(answer && answer->kind == Answer::Kind::none, "a file that is not there was named"); });
  }
  {  // The service ends the helper in the middle of a drag: nothing stays on the screen.
    Stage stage; stage.data = filesObject(paths);
    stage.run([&] { { Helper other; const auto answer = other.ask(1, ms); require(answer && answer->kind == Answer::Kind::files && shownAtPointer(), "another helper did not find the drag"); } require(!shownAtPointer(), "the window of a helper that ended"); });
  }
  std::filesystem::remove_all(folder); OleUninitialize();
}
}  // namespace
int wmain(int argc, wchar_t** argv) {
  if (argc == 2 && std::wstring(argv[1]) == L"helper") return helperEntry();
  try {
    if (argc == 2 && std::wstring(argv[1]) == L"live") {
      char* allowed = nullptr; size_t size = 0; _dupenv_s(&allowed, &size, "MULTITAP_THROWAWAY_MACHINE"); const bool yes = allowed && std::string(allowed) == "yes"; free(allowed);
      if (!yes) { std::cerr << "live moves the pointer of this desktop: MULTITAP_THROWAWAY_MACHINE=yes only on a machine made for tests\n"; return 2; }
      live();
    } else { frames(); pages(); questions(); }
    std::cout << "drag files: " << checks << " checks, 0 failures\n"; return 0;
  } catch (const std::exception& error) { std::cerr << "drag files FAILED after " << checks << " checks: " << error.what() << '\n'; return 1; }
}
