// file-drop-v1: what Windows is told while files are dragged over the window of a desktop (file_drop_target.h). Windows' calls are made
// here by hand: no real drag, the pointer and the clipboard of this PC are not touched.
#include "file_drop_target.h"
#include "drag_out_state.h"
#include <objbase.h>
#include <ole2.h>
#include <atomic>
#include <cstdio>
#include <iostream>
#include <stdexcept>
#include <vector>
namespace fs = std::filesystem;
namespace {
int checks = 0;
void expectAt(bool ok, int line) { ++checks; if (!ok) throw std::runtime_error("line " + std::to_string(line)); }
#define expect(value) expectAt(bool(value), __LINE__)

// The files of a drag as File Explorer carries them, and the words the window puts beside the pointer.
class Files final : public IDataObject {
 public:
  explicit Files(std::vector<std::wstring> paths, bool withFiles = true) : paths_(std::move(paths)), withFiles_(withFiles) {}
  struct Words { DROPIMAGETYPE image; std::wstring text, name; };
  std::vector<Words> words;
  int reads = 0;
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
    if (id != IID_IUnknown && id != IID_IDataObject) { *out = nullptr; return E_NOINTERFACE; }
    *out = this; AddRef(); return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
  ULONG STDMETHODCALLTYPE Release() override { const auto left = --references; if (!left) delete this; return left; }
  HRESULT STDMETHODCALLTYPE GetData(FORMATETC* format, STGMEDIUM* medium) override {
    if (QueryGetData(format) != S_OK) return DV_E_FORMATETC;
    ++reads;
    std::wstring list;
    for (const auto& path : paths_) { list += path; list += L'\0'; }
    list += L'\0';
    const HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + list.size() * sizeof(wchar_t));
    auto* header = static_cast<DROPFILES*>(GlobalLock(memory));
    header->pFiles = sizeof(DROPFILES); header->fWide = TRUE;
    memcpy(reinterpret_cast<uint8_t*>(header) + sizeof(DROPFILES), list.data(), list.size() * sizeof(wchar_t));
    GlobalUnlock(memory);
    medium->tymed = TYMED_HGLOBAL; medium->hGlobal = memory; medium->pUnkForRelease = nullptr;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* format) override { return withFiles_ && format->cfFormat == CF_HDROP && (format->tymed & TYMED_HGLOBAL) ? S_OK : DV_E_FORMATETC; }
  HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE SetData(FORMATETC* format, STGMEDIUM* medium, BOOL release) override {
    static const auto description = RegisterClipboardFormatW(CFSTR_DROPDESCRIPTION);
    if (format->cfFormat == description) {
      const auto* value = static_cast<DROPDESCRIPTION*>(GlobalLock(medium->hGlobal));
      words.push_back({value->type, value->szMessage, value->szInsert});
      GlobalUnlock(medium->hGlobal);
    }
    if (release) ReleaseStgMedium(medium);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD, IEnumFORMATETC**) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override { return E_NOTIMPL; }
  std::atomic<ULONG> references{1};
 private:
  std::vector<std::wstring> paths_;
  bool withFiles_;
};

struct Fixture {
  HWND window = CreateWindowExW(0, L"STATIC", L"file drop QA", WS_POPUP, 200, 100, 400, 300, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  std::vector<POINT> asked;
  int left = 0;
  std::vector<std::pair<POINT, std::vector<fs::path>>> dropped;
  std::vector<std::pair<POINT, std::shared_ptr<multitap::clipboard::PullOffer>>> handed;
  multitap::FileDropTarget::Dragged dragged;  // what the app says of the drag that comes in
  std::vector<IDataObject*> looked;
  std::unique_ptr<multitap::FileDropTarget> target;
  Fixture() {
    multitap::FileDropTarget::Hooks hooks;
    hooks.ask = [this](POINT at) { asked.push_back(at); };
    hooks.left = [this] { ++left; };
    hooks.dropped = [this](POINT at, std::vector<fs::path> paths) { dropped.emplace_back(at, std::move(paths)); };
    hooks.dragged = [this](IDataObject* data) { looked.push_back(data); return dragged; };
    hooks.handed = [this](POINT at, std::shared_ptr<multitap::clipboard::PullOffer> files) { handed.emplace_back(at, std::move(files)); };
    target = std::make_unique<multitap::FileDropTarget>(window, window, std::move(hooks), 3);
  }
  ~Fixture() { target.reset(); DestroyWindow(window); }
  // The place of the view, as Windows says it: on the screen.
  static POINTL at(long x, long y) { return {200 + x, 100 + y}; }
  DWORD enter(IDataObject* data, long x, long y, DWORD offered = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK) { DWORD effect = offered; expect(target->target()->DragEnter(data, MK_LBUTTON, at(x, y), &effect) == S_OK); return effect; }
  DWORD over(long x, long y, DWORD offered = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK) { DWORD effect = offered; expect(target->target()->DragOver(MK_LBUTTON, at(x, y), &effect) == S_OK); return effect; }
  DWORD drop(IDataObject* data, long x, long y, DWORD offered = DROPEFFECT_COPY | DROPEFFECT_MOVE) { DWORD effect = offered; expect(target->target()->Drop(data, 0, at(x, y), &effect) == S_OK); return effect; }
};
const multitap::FileDropAnswer yes{true, L"%1에 복사", L"업무용"}, no{false, L"", L""}, refused{false, L"파일 보내기가 꺼져 있어요", L""};

void aDropIsTaken() {
  Fixture f; expect(f.target->registered());
  auto* files = new Files({L"C:\\보고서\\한글 파일.hwp", L"C:\\사진"});
  // Nothing may be dropped before the session has said so; it is asked at once, in the view's own places.
  expect(f.enter(files, 10, 20) == DROPEFFECT_NONE && f.asked.size() == 1 && f.asked[0].x == 10 && f.asked[0].y == 20);
  // While it thinks, the pointer moves on: it is asked once more after its answer, about the last place, not once per movement.
  expect(f.over(11, 21) == DROPEFFECT_NONE && f.over(15, 25) == DROPEFFECT_NONE && f.asked.size() == 1);
  f.target->Answer(yes);
  expect(f.asked.size() == 2 && f.asked[1].x == 15 && f.asked[1].y == 25);
  f.target->Answer(yes);
  expect(f.asked.size() == 2 && files->words.size() == 1 && files->words[0].image == DROPIMAGE_COPY && files->words[0].text == L"%1에 복사" && files->words[0].name == L"업무용");
  // A copy, whatever the program would also allow; nothing where it does not allow a copy.
  expect(f.over(15, 25) == DROPEFFECT_COPY && f.over(15, 25, DROPEFFECT_MOVE) == DROPEFFECT_NONE);
  expect(files->reads == 0);  // the files are looked at when they are dropped, not while they are dragged
  expect(f.drop(files, 15, 25) == DROPEFFECT_COPY && f.dropped.size() == 1 && f.dropped[0].first.x == 15 && f.dropped[0].first.y == 25);
  expect(f.dropped[0].second == std::vector<fs::path>({L"C:\\보고서\\한글 파일.hwp", L"C:\\사진"}) && f.left == 0);
  expect(files->references == 1); files->Release();
}
void aPlaceThatTakesNothing() {
  Fixture f; auto* files = new Files({L"C:\\a.txt"});
  f.enter(files, 5, 5); f.target->Answer(refused);
  expect(files->words.size() == 1 && files->words[0].image == DROPIMAGE_NONE && files->words[0].text == refused.text);
  expect(f.over(5, 5) == DROPEFFECT_NONE);
  // From the picture to the bar and back: the answer follows the place.
  f.over(6, 6); f.target->Answer(yes); expect(f.over(6, 6) == DROPEFFECT_COPY);
  f.over(7, 7); f.target->Answer(no); expect(f.over(7, 7) == DROPEFFECT_NONE && files->words.back().image == DROPIMAGE_INVALID);
  expect(f.drop(files, 7, 7) == DROPEFFECT_NONE && f.dropped.empty() && f.left == 1 && files->reads == 0);
  expect(files->references == 1); files->Release();
}
void leavingAndComingBack() {
  Fixture f; auto* files = new Files({L"C:\\a.txt"});
  f.enter(files, 5, 5); f.target->Answer(yes); expect(f.over(5, 5) == DROPEFFECT_COPY);
  f.over(9, 9);  // asked, not answered yet
  expect(f.target->target()->DragLeave() == S_OK && f.left == 1 && files->words.back().image == DROPIMAGE_INVALID && files->references == 1);
  // The next drag begins before that answer: it belongs to the one that left.
  const auto asked = f.asked.size();
  expect(f.enter(files, 1, 1) == DROPEFFECT_NONE && f.asked.size() == asked);
  f.target->Answer(yes);
  expect(f.over(1, 1) == DROPEFFECT_NONE && f.asked.size() == asked + 1 && f.asked.back().x == 1);
  f.target->Answer(yes); expect(f.over(1, 1) == DROPEFFECT_COPY);
  f.target->target()->DragLeave(); f.target->Answer(yes);  // an answer after the drag left changes nothing
  expect(f.enter(files, 1, 1) == DROPEFFECT_NONE);
  f.target->target()->DragLeave(); files->Release();
}
void whatIsNoFile() {
  Fixture f; auto* text = new Files({}, false);
  expect(f.enter(text, 5, 5) == DROPEFFECT_NONE && f.asked.empty() && f.over(6, 6) == DROPEFFECT_NONE && f.asked.empty());
  f.target->target()->DragLeave(); expect(f.left == 0); text->Release();
  // More than the desktop can be handed at once, and a path that names no place on this PC.
  auto* many = new Files({L"C:\\1", L"C:\\2", L"C:\\3", L"C:\\4"});
  f.enter(many, 5, 5); f.target->Answer(yes); expect(f.over(5, 5) == DROPEFFECT_COPY && f.drop(many, 5, 5) == DROPEFFECT_NONE && f.dropped.empty() && f.left == 1); many->Release();
  auto* relative = new Files({L"a.txt"});
  f.enter(relative, 5, 5); f.target->Answer(yes); expect(f.drop(relative, 5, 5) == DROPEFFECT_NONE && f.dropped.empty()); relative->Release();
  auto* long_name = new Files({L"C:\\" + std::wstring(4000, L'가')});
  f.enter(long_name, 5, 5); f.target->Answer(yes); expect(f.drop(long_name, 5, 5) == DROPEFFECT_COPY && f.dropped.size() == 1 && f.dropped[0].second[0].native().size() == 4003); long_name->Release();
}
// desktop-drag-v1: what another desktop's window of this app drags has no paths; it is handed on as it is.
void anotherDesktopsFiles() {
  // (Only passed on here: an offer that nobody looks into.)
  int nothing = 0;
  const std::shared_ptr<multitap::clipboard::PullOffer> offer(std::make_shared<int>(), reinterpret_cast<multitap::clipboard::PullOffer*>(&nothing));
  Fixture f;
  expect(GetPropW(f.window, multitap::takes_files_property) != nullptr);
  auto* data = new Files({}, false);
  f.dragged = {true, offer};
  expect(f.enter(data, 10, 20) == DROPEFFECT_NONE && f.looked == std::vector<IDataObject*>{data} && f.asked.size() == 1);
  f.target->Answer(yes);
  expect(f.over(10, 20) == DROPEFFECT_COPY && f.over(10, 20, DROPEFFECT_MOVE) == DROPEFFECT_NONE);
  expect(f.drop(data, 12, 22) == DROPEFFECT_COPY && f.handed.size() == 1 && f.handed[0].first.x == 12 && f.handed[0].first.y == 22 && f.handed[0].second == offer);
  expect(f.dropped.empty() && f.left == 0 && data->reads == 0);
  f.handed.clear();
  // Where the desktop takes nothing it is not handed on, and nothing of it is kept.
  f.enter(data, 5, 5); f.target->Answer(refused);
  expect(f.drop(data, 5, 5) == DROPEFFECT_NONE && f.handed.empty() && f.left == 1 && offer.use_count() == 2);
  f.enter(data, 5, 5); f.target->Answer(yes); f.target->target()->DragLeave();
  expect(f.left == 2 && offer.use_count() == 2);
  // The next drag is another program's: its files have paths, and the ones before are not mistaken for them.
  f.dragged = {};
  auto* files = new Files({L"C:\\a.txt"});
  f.enter(files, 5, 5); f.target->Answer(yes);
  expect(f.drop(files, 5, 5) == DROPEFFECT_COPY && f.handed.empty() && f.dropped.size() == 1);
  // This window's own files, which may have paths too (they would come through the thread that waits for them here): not taken.
  f.dragged = {true, nullptr};
  const auto asked = f.asked.size();
  expect(f.enter(files, 5, 5) == DROPEFFECT_NONE && f.over(6, 6) == DROPEFFECT_NONE && f.asked.size() == asked);
  const auto reads = files->reads;
  expect(f.drop(files, 6, 6) == DROPEFFECT_NONE && f.dropped.size() == 1 && files->reads == reads);
  expect(files->references == 1 && data->references == 1); files->Release(); data->Release();
  const HWND window = f.window;
  f.target.reset();
  expect(GetPropW(window, multitap::takes_files_property) == nullptr);
}
void theWindowGoes() {
  auto* files = new Files({L"C:\\a.txt"}); IDropTarget* held = nullptr;
  { Fixture f; f.enter(files, 5, 5); f.target->Answer(yes); held = f.target->target(); held->AddRef(); }
  // Windows may still hold it for a call under way.
  DWORD effect = DROPEFFECT_COPY;
  expect(files->references == 1 && held->DragOver(0, {205, 105}, &effect) == S_OK && effect == DROPEFFECT_NONE);
  effect = DROPEFFECT_COPY; expect(held->Drop(files, 0, {205, 105}, &effect) == S_OK && effect == DROPEFFECT_NONE);
  expect(held->Release() == 0 && files->references == 1); files->Release();
}
// The window closes while its drop target asks what comes in (the question lets other calls in): what it asks with lasts until it is
// answered, and nothing is taken any more.
void theWindowGoesWhileItIsAsked() {
  struct Noted { std::string text; std::vector<std::string>* said; ~Noted() { said->push_back("gone"); } };
  std::vector<std::string> said;
  const HWND window = CreateWindowExW(0, L"STATIC", L"file drop QA", WS_POPUP, 200, 100, 400, 300, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  std::unique_ptr<multitap::FileDropTarget> target;
  multitap::FileDropTarget::Hooks hooks;
  hooks.ask = [&](POINT) { said.push_back("asked"); };
  hooks.dragged = [&, noted = std::shared_ptr<Noted>(new Noted{"a text of its own, longer than what fits in place", &said})](IDataObject*) {
    target.reset();
    said.push_back(noted->text);
    return multitap::FileDropTarget::Dragged{};
  };
  target = std::make_unique<multitap::FileDropTarget>(window, window, std::move(hooks), 3);
  auto* held = target->target(); held->AddRef();
  auto* files = new Files({L"C:\\a.txt"});
  DWORD effect = DROPEFFECT_COPY;
  expect(held->DragEnter(files, MK_LBUTTON, {205, 105}, &effect) == S_OK && effect == DROPEFFECT_NONE);
  expect(said == std::vector<std::string>({"a text of its own, longer than what fits in place", "gone"}));
  expect(held->Release() == 0); held = nullptr;
  expect(files->references == 1); files->Release();
  DestroyWindow(window);
}
}  // namespace
int main() {
  if (FAILED(OleInitialize(nullptr))) return 2;
  const struct { const char* name; void (*run)(); } cases[] = {{"a drop is taken", aDropIsTaken}, {"a place that takes nothing", aPlaceThatTakesNothing},
      {"leaving and coming back", leavingAndComingBack}, {"what is no file", whatIsNoFile}, {"another desktop's files", anotherDesktopsFiles}, {"the window goes", theWindowGoes},
      {"the window goes while it is asked", theWindowGoesWhileItIsAsked}};
  int failed = 0;
  for (const auto& value : cases) try { value.run(); } catch (const std::exception& error) { ++failed; std::cerr << value.name << ": " << error.what() << '\n'; }
  OleUninitialize();
  std::cout << "{\"kind\":\"file-drop-target\",\"checks\":" << checks << ",\"failed\":" << failed << ",\"pointerTouched\":false,\"clipboardTouched\":false}\n";
  return failed;
}
