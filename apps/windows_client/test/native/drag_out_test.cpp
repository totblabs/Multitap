// file-drag-v1 on the PC (drag_out.h): files dragged out of the picture of a desktop. Alone: what needs no pointer. `live`: real drags of
// the mouse from a window of this process into windows of another one and into a folder of File Explorer. It moves the pointer and presses
// its button: only for a machine made for tests (MULTITAP_THROWAWAY_MACHINE=yes).
#include "drag_out.h"
#include <bcrypt.h>
#include <dbghelp.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <windowsx.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <vector>
#include "drag_out_state.h"
#include "file_drop_target.h"
#include "storage.hpp"

using Microsoft::WRL::ComPtr;
using multitap::DragOut;
using multitap::DragOutEnd;
using multitap::DragOutOffer;
namespace clip = multitap::clipboard;
namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

namespace {
int checks = 0;
void require(bool ok, const std::string& what) { ++checks; if (!ok) throw std::runtime_error(what); }
bool until(const std::function<bool()>& done, uint64_t limit = 5000) {
  for (const auto began = GetTickCount64(); GetTickCount64() - began < limit; Sleep(5)) if (done()) return true;
  return done();
}
std::string sha256(const Bytes& bytes) {
  BCRYPT_ALG_HANDLE algorithm = nullptr;
  uint8_t digest[32]{};
  BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
  uint8_t none = 0;
  BCryptHash(algorithm, nullptr, 0, bytes.empty() ? &none : const_cast<uint8_t*>(bytes.data()), ULONG(bytes.size()), digest, sizeof(digest));
  BCryptCloseAlgorithmProvider(algorithm, 0);
  static const char* hex = "0123456789abcdef";
  std::string text;
  for (const auto part : digest) { text += hex[part >> 4]; text += hex[part & 15]; }
  return text;
}
Bytes made(size_t size, uint8_t seed) { Bytes bytes(size); for (size_t at = 0; at < size; ++at) bytes[at] = uint8_t(at * 31 + at / 251 + seed); return bytes; }

// Where every other thread of this process stands (names of exports only): for a drag that does not end.
std::string stacks() {
  static std::once_flag once;
  std::call_once(once, [] { SymSetOptions(SYMOPT_DEFERRED_LOADS | SYMOPT_UNDNAME); SymInitialize(GetCurrentProcess(), nullptr, TRUE); });
  std::string text;
  const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  THREADENTRY32 entry{sizeof(entry)};
  for (BOOL more = Thread32First(all, &entry); more; more = Thread32Next(all, &entry)) {
    if (entry.th32OwnerProcessID != GetCurrentProcessId() || entry.th32ThreadID == GetCurrentThreadId()) continue;
    const HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, entry.th32ThreadID);
    if (!thread) continue;
    std::vector<DWORD64> places;
    alignas(16) CONTEXT context{};
    context.ContextFlags = CONTEXT_FULL;
    if (SuspendThread(thread) != DWORD(-1)) {
      if (GetThreadContext(thread, &context)) {
        STACKFRAME64 frame{};
        frame.AddrPC = {context.Rip, 0, AddrModeFlat};
        frame.AddrFrame = {context.Rbp, 0, AddrModeFlat};
        frame.AddrStack = {context.Rsp, 0, AddrModeFlat};
        while (places.size() < 24 && StackWalk64(IMAGE_FILE_MACHINE_AMD64, GetCurrentProcess(), thread, &frame, &context, nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr) && frame.AddrPC.Offset) places.push_back(frame.AddrPC.Offset);
      }
      ResumeThread(thread);
    }
    CloseHandle(thread);
    text += "\n  thread " + std::to_string(entry.th32ThreadID) + ":";
    for (const auto place : places) {
      alignas(SYMBOL_INFO) char room[sizeof(SYMBOL_INFO) + 256]{};
      auto* symbol = reinterpret_cast<SYMBOL_INFO*>(room);
      symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
      symbol->MaxNameLen = 255;
      IMAGEHLP_MODULE64 module{sizeof(module)};
      DWORD64 into = 0;
      text += std::string(" ") + (SymGetModuleInfo64(GetCurrentProcess(), place, &module) ? module.ModuleName : "?") + "!" + (SymFromAddr(GetCurrentProcess(), place, &into, symbol) ? symbol->Name + ("+" + std::to_string(into)) : std::to_string(place - module.BaseOfImage));
    }
  }
  CloseHandle(all);
  return text;
}

// ---- what the files are dropped on, in a process of its own ------------------------------------------------------------------------
void write(const fs::path& path, const std::string& text) { { std::ofstream out(path.native() + L".part", std::ios::binary); out << text; } fs::rename(path.native() + L".part", path); }
std::string read(const fs::path& path) { std::ifstream in(path, std::ios::binary); std::stringstream text; text << in.rdbuf(); return text.str(); }

// The files of a drag as a program sees them that reads them inside its Drop: "name size sha256" per file.
std::string virtualFiles(IDataObject* data) {
  FORMATETC list{CLIPFORMAT(RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW)), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
  STGMEDIUM medium{};
  HRESULT result = data->GetData(&list, &medium);
  if (FAILED(result)) return "no list " + std::to_string(result);
  std::string text;
  const auto* group = static_cast<const FILEGROUPDESCRIPTORW*>(GlobalLock(medium.hGlobal));
  for (UINT at = 0; at < group->cItems; ++at) {
    const auto& file = group->fgd[at];
    const std::string name = fs::path(file.cFileName).u8string();
    if (file.dwFlags & FD_ATTRIBUTES && file.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { text += name + " folder\n"; continue; }
    FORMATETC contents{CLIPFORMAT(RegisterClipboardFormatW(CFSTR_FILECONTENTS)), nullptr, DVASPECT_CONTENT, LONG(at), TYMED_ISTREAM};
    STGMEDIUM part{};
    result = data->GetData(&contents, &part);
    if (FAILED(result) || part.tymed != TYMED_ISTREAM) { text += name + " unread " + std::to_string(result) + "\n"; continue; }
    Bytes bytes, block(65536);
    for (;;) {
      ULONG count = 0;
      result = part.pstm->Read(block.data(), ULONG(block.size()), &count);
      bytes.insert(bytes.end(), block.begin(), block.begin() + count);
      if (FAILED(result) || !count) break;
    }
    ReleaseStgMedium(&part);
    text += name + " " + (FAILED(result) ? "broken" : std::to_string(bytes.size()) + " " + sha256(bytes)) + "\n";
  }
  GlobalUnlock(medium.hGlobal);
  ReleaseStgMedium(&medium);
  return text;
}
std::string realFiles(IDataObject* data) {
  FORMATETC list{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
  STGMEDIUM medium{};
  const HRESULT result = data->GetData(&list, &medium);
  if (FAILED(result)) return "no files " + std::to_string(result);
  std::string text;
  const auto drop = static_cast<HDROP>(medium.hGlobal);
  for (UINT at = 0, count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0); at < count; ++at) {
    wchar_t path[MAX_PATH]{};
    DragQueryFileW(drop, at, path, MAX_PATH);
    const std::string name = fs::path(path).filename().u8string();
    if (fs::is_directory(path)) { text += name + " folder\n"; continue; }
    const auto bytes = read(path);
    text += name + " " + std::to_string(bytes.size()) + " " + sha256(Bytes(bytes.begin(), bytes.end())) + "\n";
  }
  ReleaseStgMedium(&medium);
  return text;
}
class Taker final : public IDropTarget {
 public:
  Taker(std::wstring mode, fs::path folder) : mode_(std::move(mode)), folder_(std::move(folder)) {}
  STDMETHODIMP QueryInterface(REFIID id, void** out) override {
    if (id == IID_IUnknown || id == IID_IDropTarget) { *out = static_cast<IDropTarget*>(this); return S_OK; }
    *out = nullptr;
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return 2; }
  STDMETHODIMP_(ULONG) Release() override { return 1; }
  STDMETHODIMP DragEnter(IDataObject* data, DWORD, POINTL, DWORD* effect) override {
    // A program that looks at the files while the pointer only passes over it.
    std::string text = "entered\n";
    if (mode_ == L"real") text += realFiles(data);
    std::error_code ignored;
    fs::remove(folder_ / L"entered.txt", ignored);
    write(folder_ / L"entered.txt", text);
    if (mode_ == L"hung") Sleep(15000);
    return DragOver(0, {}, effect);
  }
  STDMETHODIMP DragOver(DWORD, POINTL, DWORD* effect) override { *effect = mode_ == L"none" ? DROPEFFECT_NONE : *effect & DROPEFFECT_COPY; return S_OK; }
  STDMETHODIMP DragLeave() override { std::error_code ignored; fs::remove(folder_ / L"left.txt", ignored); write(folder_ / L"left.txt", "left"); return S_OK; }
  STDMETHODIMP Drop(IDataObject* data, DWORD, POINTL, DWORD* effect) override {
    write(folder_ / L"dropping.txt", "dropping");
    if (mode_ == L"slow") Sleep(5000);
    const auto text = mode_ == L"real" ? realFiles(data) : virtualFiles(data);
    *effect = DROPEFFECT_COPY;
    write(folder_ / L"dropped.txt", text);
    return S_OK;
  }

 private:
  std::wstring mode_;
  fs::path folder_;
};
// drag_out_test target <virtual|real|none|accepts|bare|hung|slow> <folder> <y>: a window at 700,y until <folder>\end is there. accepts:
// only by WM_DROPFILES; bare: it knows nothing of drags; hung: it does not answer; slow: it begins to read after 5 s inside its Drop.
int target(const std::wstring& mode, const fs::path& folder, int y) {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  if (FAILED(OleInitialize(nullptr))) return 3;
  WNDCLASSW type{};
  type.lpfnWndProc = DefWindowProcW;
  type.hInstance = GetModuleHandleW(nullptr);
  type.lpszClassName = L"Multitap.DragOutTarget";
  type.hbrBackground = HBRUSH(COLOR_WINDOW + 1);
  type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  RegisterClassW(&type);
  const HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, type.lpszClassName, L"target", WS_POPUP, 700, y, 240, 240, nullptr, nullptr, type.hInstance, nullptr);
  ShowWindow(window, SW_SHOWNOACTIVATE);
  Taker taker(mode, folder);
  if (mode == L"accepts") DragAcceptFiles(window, TRUE);
  else if (mode != L"bare" && FAILED(RegisterDragDrop(window, &taker))) return 4;
  write(folder / L"ready.txt", "ready");
  MSG message{};
  for (const auto began = GetTickCount64(); !fs::exists(folder / L"end") && GetTickCount64() - began < 60000;) {
    MsgWaitForMultipleObjectsEx(0, nullptr, 20, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&message); DispatchMessageW(&message); }
  }
  RevokeDragDrop(window);
  DestroyWindow(window);
  OleUninitialize();
  return 0;
}

// ---- the app's side ----------------------------------------------------------------------------------------------------------------
struct Item { std::wstring name; bool folder; Bytes bytes; };
constexpr UINT kWork = WM_APP + 1;
constexpr POINT kInside{400, 420}, kOutside{820, 420}, kAbove{820, 140};

// The mouse as a real one gives it, not only the pointer put elsewhere: Windows says of the buttons then what it has noted of them.
void place(int x, int y) {
  INPUT input{};
  input.type = INPUT_MOUSE;
  input.mi.dx = LONG((x * 65536LL + 32768) / GetSystemMetrics(SM_CXSCREEN));
  input.mi.dy = LONG((y * 65536LL + 32768) / GetSystemMetrics(SM_CYSCREEN));
  input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
  SendInput(1, &input, sizeof(input));
}
void move(POINT at) {
  // As a hand does it: a drag begins with a movement, and a window learns of the pointer by one.
  POINT from{};
  GetCursorPos(&from);
  for (int step = 1; step <= 8; ++step) { place(from.x + (at.x - from.x) * step / 8, from.y + (at.y - from.y) * step / 8); Sleep(12); }
}
void button(bool down) { INPUT input{}; input.type = INPUT_MOUSE; input.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP; SendInput(1, &input, sizeof(input)); }

// The window with the picture. Everything the files need (their list, their bytes) comes through its thread, as in the app.
struct App {
  struct Range { size_t file; uint64_t offset; };
  std::vector<Item> items;
  DWORD listDelay = 30, chunkDelay = 0;  // the desktop's answers take a while
  bool withReal = false, unlisted = false;
  HWND window = nullptr, view = nullptr;
  std::unique_ptr<DragOut> drag;
  std::shared_ptr<clip::PullOffer> offer, real;
  std::mutex mutex;
  std::deque<std::function<void()>> work;
  std::map<std::string, int> seen;
  std::vector<std::string> ended;
  std::vector<std::pair<UINT, POINT>> mouse;
  std::string invented;  // presses and releases that only a movement, or a pointer said to have left, told of
  bool tracked = false;  // a leave was asked for
  bool held = false;     // what the picture last heard of the button
  int requests = 0, starts = 0;
  uint64_t longest = 0, last = 0;  // the longest time the window's thread did not come round
  std::optional<std::string> refused;

  void post(std::function<void()> act) { { std::lock_guard lock(mutex); work.push_back(std::move(act)); } PostMessageW(window, kWork, 0, 0); }
  template <class T> T get(const std::function<T()>& value) { std::lock_guard lock(mutex); return value(); }
  int count(const std::string& what) { std::lock_guard lock(mutex); return seen[what]; }
  void saw(const std::string& what) { std::lock_guard lock(mutex); ++seen[what]; }

  std::vector<clip::Item> list(std::vector<int64_t>& times) {
    std::vector<clip::Item> entries;
    for (const auto& item : items) {
      clip::Item entry;
      entry.kind = item.folder ? "dir" : "file";
      entry.name = item.name;
      entry.size = item.bytes.size();
      entry.attributes = item.folder ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE;
      entries.push_back(std::move(entry));
      times.push_back(1'760'000'000'000);
    }
    return entries;
  }
  clip::PullHooks hooks(std::shared_ptr<std::weak_ptr<clip::PullOffer>> holder) {
    clip::PullHooks hooks;
    hooks.request = [this, holder](uint64_t id, const std::string&, size_t file, uint64_t offset) {
      post([this, holder, id, file, offset] {
        ++requests;
        std::vector<const Item*> files;
        for (const auto& item : items) if (!item.folder) files.push_back(&item);
        serve(holder, id, files.at(file)->bytes, offset);
      });
    };
    hooks.cancel = [this](uint64_t) { saw("cancel"); };
    hooks.ackChunk = [](uint64_t, size_t, uint64_t) {};
    hooks.failed = [this](uint64_t, size_t, const std::string& reason) { saw("failed " + reason); };
    hooks.manifest = [this, holder](const std::string&) {
      saw("list");
      std::thread([this, holder] {
        Sleep(listDelay);
        post([this, holder] {
          const auto live = holder->lock();
          if (!live) return;
          if (unlisted) { live->failManifest("clipboard_transfer_failed"); return; }
          std::vector<int64_t> times;
          auto entries = list(times);
          live->deliverManifest(std::move(entries), std::move(times));
        });
      }).detach();
    };
    hooks.manifestCancel = [this](const std::string&, const std::string&) { saw("list cancel"); };
    return hooks;
  }
  void serve(std::shared_ptr<std::weak_ptr<clip::PullOffer>> holder, uint64_t id, const Bytes& bytes, uint64_t offset) {
    const auto live = holder->lock();
    if (!live) return;
    const auto size = std::min<uint64_t>(46080, bytes.size() - offset);
    if (size) live->deliver(id, offset, Bytes(bytes.begin() + ptrdiff_t(offset), bytes.begin() + ptrdiff_t(offset + size)));
    if (offset + size == bytes.size()) { live->finish(id, sha256(bytes)); return; }
    if (!chunkDelay) { post([=, this_ = this, &bytes] { this_->serve(holder, id, bytes, offset + size); }); return; }
    std::thread([this, holder, id, &bytes, next = offset + size] { Sleep(chunkDelay); post([this, holder, id, &bytes, next] { serve(holder, id, bytes, next); }); }).detach();
  }
  // What the session does when the pointer has left the picture and the desktop says that it drags files.
  void grab() {
    ++starts;
    auto holder = std::make_shared<std::weak_ptr<clip::PullOffer>>();
    offer = clip::PullOffer::createDeferred("grab-" + std::to_string(starts), hooks(holder), {}, {});
    *holder = offer;
    DragOutOffer out;
    out.offer = offer;
    if (withReal) out.real = [this](std::function<bool()> refuse) -> std::shared_ptr<clip::PullOffer> {
      std::vector<clip::Item> entries;
      std::vector<int64_t> times;
      if (!offer->listed(entries, times)) return nullptr;
      auto held = std::make_shared<std::weak_ptr<clip::PullOffer>>();
      clip::PullOptions options;
      options.explorerProgress = false;
      options.prefetchDepth = clip::maxPrefetchDepth;
      options.refuseHdrop = std::move(refuse);
      options.storage = std::make_shared<clip::Storage>(folder / L"received");
      options.stagingParent = options.storage->parent();
      auto files = clip::PullOffer::create("grab-" + std::to_string(starts), std::move(entries), std::move(times), hooks(held), {}, options);
      *held = files;
      if (!files->realFiles()) return nullptr;
      real = files;
      return files;
    };
    const auto end = drag->Start("grab-" + std::to_string(starts), std::move(out));
    if (end) { std::lock_guard lock(mutex); refused = name(*end); }
  }
  static std::string name(DragOutEnd end) { return end == DragOutEnd::dropped ? "dropped" : end == DragOutEnd::back ? "back" : end == DragOutEnd::held ? "held" : "cancelled"; }
  static LRESULT CALLBACK procedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* self = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, message, wparam, lparam);
    if (hwnd == self->view) {
      if (message == WM_LBUTTONDOWN || message == WM_LBUTTONUP || message == WM_MOUSEMOVE) {
        std::lock_guard lock(self->mutex);
        self->mouse.push_back({message, {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)}});
        // Flutter's view takes the buttons of every movement for what is held: one that says otherwise is a press or a release to it.
        const bool held = message == WM_MOUSEMOVE ? (wparam & MK_LBUTTON) != 0 : message == WM_LBUTTONDOWN;
        if (message == WM_MOUSEMOVE && held != self->held) self->invented += std::string(held ? "a press" : "a release") + " at " + std::to_string(GET_X_LPARAM(lparam)) + "," + std::to_string(GET_Y_LPARAM(lparam)) + "; ";
        self->held = held;
      }
      // As Flutter's view does.
      if (message == WM_MOUSEMOVE && !self->tracked) { TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0}; self->tracked = TrackMouseEvent(&track) != FALSE; }
      if (message == WM_LBUTTONDOWN) { SetCapture(hwnd); self->drag->Arm(); }
      if (message == WM_LBUTTONUP) { ReleaseCapture(); self->drag->Disarm(); }
      if (message == WM_MOUSELEAVE) {
        // To Flutter the pointer is gone, its press with it: the next movement begins another one.
        self->saw("leave");
        self->tracked = false;
        std::lock_guard lock(self->mutex);
        if (std::exchange(self->held, false)) self->invented += "a leave; ";
      }
    } else {
      if (message == DragOut::message) { self->drag->Finished(); return 0; }
      if (message == WM_TIMER && wparam == DragOut::timer) { self->drag->Tick(); return 0; }
      if (message == kWork) {
        std::function<void()> act;
        { std::lock_guard lock(self->mutex); if (self->work.empty()) return 0; act = std::move(self->work.front()); self->work.pop_front(); }
        act();
        return 0;
      }
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
  }
  fs::path folder;
  explicit App(fs::path place) : folder(std::move(place)) {
    static const ATOM type = [] {
      WNDCLASSW value{};
      value.lpfnWndProc = procedure;
      value.hInstance = GetModuleHandleW(nullptr);
      value.lpszClassName = L"Multitap.DragOutApp";
      value.hbrBackground = HBRUSH(COLOR_WINDOW + 1);
      value.hCursor = LoadCursorW(nullptr, IDC_ARROW);
      return RegisterClassW(&value);
    }();
    require(type != 0, "no window class");
    window = CreateWindowExW(WS_EX_TOPMOST, L"Multitap.DragOutApp", L"app", WS_POPUP, 300, 300, 240, 240, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    view = CreateWindowExW(0, L"Multitap.DragOutApp", L"view", WS_CHILD | WS_VISIBLE, 0, 0, 240, 240, window, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetWindowLongPtrW(window, GWLP_USERDATA, LONG_PTR(this));
    SetWindowLongPtrW(view, GWLP_USERDATA, LONG_PTR(this));
    DragOut::Hooks hooks;
    hooks.outside = [this](bool outside) { saw(outside ? "outside" : "inside"); if (outside) grab(); };
    hooks.ended = [this](const std::string& id, DragOutEnd end) { std::lock_guard lock(mutex); ended.push_back(id + " " + name(end)); };
    drag = std::make_unique<DragOut>(window, view, std::move(hooks));
  }
  ~App() {
    if (offer) offer->shutdown("clipboard_offer_expired");
    if (real) real->shutdown("clipboard_offer_expired");
    drag.reset();
    SetWindowLongPtrW(view, GWLP_USERDATA, 0);
    SetWindowLongPtrW(window, GWLP_USERDATA, 0);
    DestroyWindow(window);
  }
  void pump(const std::function<bool()>& done, uint64_t limit) {
    MSG message{};
    last = GetTickCount64();
    for (const auto began = last; !done() && GetTickCount64() - began < limit;) {
      MsgWaitForMultipleObjectsEx(0, nullptr, 5, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
      while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&message); DispatchMessageW(&message); }
      const auto now = GetTickCount64();
      longest = std::max(longest, now - last);
      last = now;
    }
  }
  // `steps` is the hand, on a thread of its own; the window's thread serves until it is done.
  void run(const std::function<void()>& steps) {
    ShowWindow(window, SW_SHOW);
    SetForegroundWindow(window);
    std::exception_ptr failure;
    std::atomic<bool> over{false};
    std::thread hand([&] {
      try { steps(); } catch (...) { failure = std::current_exception(); }
      if (failure) button(false);
      over = true;
    });
    pump([&] { return over.load(); }, 60000);
    hand.join();
    pump([] { return false; }, 60);
    if (failure) std::rethrow_exception(failure);
    require(invented.empty(), "movements told the picture of presses that were none: " + invented + told());
  }
  void press() {
    SetCursorPos(kInside.x, kInside.y);
    Sleep(150);
    button(true);
    require(until([&] { return get<bool>([&] { return std::any_of(mouse.begin(), mouse.end(), [](const auto& event) { return event.first == WM_LBUTTONDOWN; }); }); }), "the press did not arrive");
  }
  bool over(const std::string& what) { return until([&] { return get<bool>([&] { return std::find(ended.begin(), ended.end(), what) != ended.end(); }); }, 20000); }
  int ups() { return get<int>([&] { return int(std::count_if(mouse.begin(), mouse.end(), [](const auto& event) { return event.first == WM_LBUTTONUP; })); }); }
  std::string stuck() { return told() + stacks(); }
  std::string told() { std::lock_guard lock(mutex); std::string text; for (const auto& one : ended) text += one + "; "; if (refused) text += "refused " + *refused; for (const auto& [what, times] : seen) text += ", " + what + " " + std::to_string(times); return text + " | " + around(); }
  // Who has the mouse and the drag, for a step that failed.
  std::string around() {
    const auto kind = [](HWND hwnd) { wchar_t type[64]{}; if (!hwnd || !GetClassNameW(hwnd, type, 64)) return std::string("none"); return fs::path(type).u8string(); };
    POINT at{};
    GetCursorPos(&at);
    GUITHREADINFO info{sizeof(info)};
    GetGUIThreadInfo(GetWindowThreadProcessId(window, nullptr), &info);
    return "requests " + std::to_string(requests) + ", button " + ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) ? "held" : "up") + ", drags " + std::to_string(multitap::drags_under_way) +
        ", pointer over " + kind(WindowFromPoint(at)) + ", in front " + kind(GetForegroundWindow()) + ", capture " + kind(info.hwndCapture) +
        (offer ? std::string(", files ") + (offer->used() ? "asked for" : "not asked for") + (offer->reading() ? ", being read" : "") : "") + ", ups " + std::to_string(std::count_if(mouse.begin(), mouse.end(), [](const auto& event) { return event.first == WM_LBUTTONUP; }));
  }
};
struct Target {
  fs::path folder;
  HANDLE process = nullptr;
  Target(const std::wstring& mode, fs::path place, int y = 300) : folder(std::move(place)) {
    fs::remove_all(folder);
    fs::create_directories(folder);
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring line = L"\"" + std::wstring(path) + L"\" target " + mode + L" \"" + folder.wstring() + L"\" " + std::to_wstring(y);
    STARTUPINFOW start{sizeof(start)};
    PROCESS_INFORMATION info{};
    require(CreateProcessW(path, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &start, &info), "the target does not start");
    process = info.hProcess;
    CloseHandle(info.hThread);
    require(until([&] { return fs::exists(folder / L"ready.txt"); }), "the target is not ready");
  }
  ~Target() {
    std::ofstream(folder / L"end") << "end";
    if (WaitForSingleObject(process, 5000) != WAIT_OBJECT_0) TerminateProcess(process, 1);
    CloseHandle(process);
  }
  bool has(const wchar_t* name, uint64_t limit = 20000) { return until([&] { return fs::exists(folder / name); }, limit); }
  // The drag is over it. Seen once, with the first drag of a machine: a pointer that already rests there when the drag begins is not
  // told to the program until it moves, as the one in a hand does.
  bool reached() {
    if (has(L"entered.txt", 2000)) return true;
    for (int n = 0; n < 40; ++n) {
      POINT at{};
      GetCursorPos(&at);
      place(at.x + (n % 2 ? -1 : 1), at.y);
      if (has(L"entered.txt", 250)) { std::cout << "a pointer at rest did not reach the program, a movement did\n"; return true; }
    }
    return false;
  }
};
// Another window of this process, from `x` to 940. (Not a STATIC: to its own thread the pointer is never over one, but over what is below.)
HWND beside(int x, int y) {
  static const ATOM type = [] {
    WNDCLASSW value{};
    value.lpfnWndProc = DefWindowProcW;
    value.hInstance = GetModuleHandleW(nullptr);
    value.lpszClassName = L"Multitap.DragOutBeside";
    value.hbrBackground = HBRUSH(COLOR_WINDOW + 1);
    value.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    return RegisterClassW(&value);
  }();
  require(type != 0, "no window class");
  const HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, L"Multitap.DragOutBeside", L"beside", WS_POPUP, x, y, 940 - x, 240, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  ShowWindow(window, SW_SHOWNOACTIVATE);
  return window;
}
// Where the app's own window ends (App): one that begins there touches it, and the pointer is over nothing else on its way.
constexpr int kEdge = 540;
// Another desktop's window of the app, on the same thread: it is handed the files as the offer they are (desktop-drag-v1).
struct Other {
  HWND window;
  std::unique_ptr<multitap::FileDropTarget> target;
  std::atomic<int> asked{0}, left{0}, paths{0}, taken{0};
  std::shared_ptr<clip::PullOffer> files;
  bool takes;
  Other(App& app, bool takes = true, int x = kEdge, int y = 300) : window(beside(x, y)), takes(takes) {
    multitap::FileDropTarget::Hooks hooks;
    // The session answers a message later.
    hooks.ask = [this, &app](POINT) { ++asked; app.post([this] { if (target) target->Answer({this->takes, L"", L""}); }); };
    hooks.left = [this] { ++left; };
    hooks.dropped = [this](POINT, std::vector<fs::path>) { ++paths; };
    hooks.dragged = [this](IDataObject* data) {
      auto from = DragOut::From(data);
      return multitap::FileDropTarget::Dragged{from.has_value(), from && from->window != window ? from->offer : nullptr};
    };
    hooks.handed = [this](POINT, std::shared_ptr<clip::PullOffer> offer) { files = std::move(offer); ++taken; };
    target = std::make_unique<multitap::FileDropTarget>(window, window, std::move(hooks), clip::maxEntries);
    require(target->registered(), "the other window takes no files");
  }
  ~Other() { target.reset(); DestroyWindow(window); }
};
// What the other desktop is sent: the list and the bytes of each file, read as its session reads them.
std::string passedOn(const std::shared_ptr<clip::PullOffer>& files, const std::vector<Item>& items) {
  const auto failure = files->awaitListFor([] {});
  if (!failure.empty()) return "no list: " + failure;
  const auto offer = clip::SourceOffer::fromOffer("drop-1", files);
  std::string text;
  size_t ordinal = 0;
  for (const auto& item : items) {
    if (item.folder) { text += fs::path(item.name).u8string() + " folder\n"; continue; }
    const auto reader = offer->open(ordinal++, 0);
    Bytes bytes;
    for (;;) { const auto piece = reader->next(65536); if (piece.empty()) break; bytes.insert(bytes.end(), piece.begin(), piece.end()); }
    text += fs::path(item.name).u8string() + " " + std::to_string(bytes.size()) + " " + sha256(bytes) + "\n";
  }
  return text;
}
std::string expected(const std::vector<Item>& items) {
  std::string text;
  for (const auto& item : items) text += fs::path(item.name).u8string() + " " + (item.folder ? std::string("folder") : std::to_string(item.bytes.size()) + " " + sha256(item.bytes)) + "\n";
  return text;
}

void alone() {
  require(!DragOut::Active() && !multitap::drag_escaped, "a drag before any");
  const HWND window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  const HWND view = CreateWindowExW(0, L"STATIC", L"", WS_CHILD, 0, 0, 10, 10, window, nullptr, GetModuleHandleW(nullptr), nullptr);
  int outside = 0, ended = 0;
  {
    DragOut drag(window, view, {[&](bool) { ++outside; }, [&](const std::string&, DragOutEnd) { ++ended; }});
    require(drag.Start("grab-1", {}) == std::optional(DragOutEnd::cancelled), "a drag without files began");
    drag.Finished();
    drag.Tick();
    drag.Disarm();
    if (!(GetAsyncKeyState(VK_LBUTTON) & 0x8000)) {
      drag.Arm();
      drag.Tick();
      drag.Tick();
      DragOutOffer offer;
      clip::PullHooks hooks;
      hooks.request = [](uint64_t, const std::string&, size_t, uint64_t) {};
      hooks.cancel = [](uint64_t) {};
      hooks.failed = [](uint64_t, size_t, const std::string&) {};
      hooks.ackChunk = [](uint64_t, size_t, uint64_t) {};
      hooks.manifest = [](const std::string&) {};
      hooks.manifestCancel = [](const std::string&, const std::string&) {};
      offer.offer = clip::PullOffer::createDeferred("grab-2", std::move(hooks), {}, {});
      const auto end = drag.Start("grab-2", offer);
      require(end && *end != DragOutEnd::dropped, "a drag began without a button held");
      require(!offer.offer->used(), "files were asked for without a drag");
    }
  }
  {  // What the other windows of the app know a drag by: its mark, which only this process reads, and only while it is dragged.
    clip::PullHooks hooks;
    hooks.request = [](uint64_t, const std::string&, size_t, uint64_t) {};
    hooks.cancel = [](uint64_t) {};
    hooks.failed = [](uint64_t, size_t, const std::string&) {};
    hooks.ackChunk = [](uint64_t, size_t, uint64_t) {};
    hooks.manifest = [](const std::string&) {};
    hooks.manifestCancel = [](const std::string&, const std::string&) {};
    const auto offer = clip::PullOffer::createDeferred("grab-3", std::move(hooks), {}, {});
    ComPtr<IDataObject> data;
    data.Attach(offer->dataObject());
    require(clip::PullOffer::markOf(data.Get()) == 0 && clip::PullOffer::markOf(nullptr) == 0, "an offer without a mark has one");
    offer->mark(77);
    require(clip::PullOffer::markOf(data.Get()) == 77 && !DragOut::From(data.Get()), "a mark that belongs to no drag was taken for one");
    require(!offer->used(), "reading the mark counts as asking for the files");
    ComPtr<IEnumFORMATETC> formats;
    require(SUCCEEDED(data->EnumFormatEtc(DATADIR_GET, &formats)), "no formats");
    for (FORMATETC format{}; formats->Next(1, &format, nullptr) == S_OK;) require(format.cfFormat != RegisterClipboardFormatW(L"Multitap.DragMark"), "the mark is shown to other programs");
    offer->shutdown("clipboard_offer_expired");
    require(clip::PullOffer::markOf(data.Get()) == 0, "files that are gone still have their mark");
  }
  require(!outside && !ended && !DragOut::Active(), "something was told without a drag");
  DestroyWindow(window);
}

const std::vector<Item>& several() {
  static const std::vector<Item> items{{L"\xD55C\xAE00 \xBB38\xC11C.txt", false, made(1200, 1)}, {L"folder", true, {}}, {L"folder\\inner.bin", false, made(300000, 2)}, {L"empty.txt", false, {}}};
  return items;
}
void explorer(const fs::path& folder, const std::wstring& name);
void live(int explorers) {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  require(SUCCEEDED(OleInitialize(nullptr)), "OLE");
  auto folder = fs::temp_directory_path() / L"multitap-drag-out";
  fs::remove_all(folder);
  fs::create_directories(folder);
  folder = fs::canonical(folder);
  const auto& several = ::several();
  if (explorers > 1) {
    int failed = 0;
    for (int n = 0; n < explorers; ++n) try { explorer(folder, L"explorer" + std::to_wstring(n)); } catch (const std::exception& error) { ++failed; std::cout << "File Explorer, time " << n + 1 << ": " << error.what() << "\n"; }
    require(!failed, std::to_string(failed) + " of " + std::to_string(explorers) + " drags into File Explorer failed");
    OleUninitialize();
    return;
  }
  {  // A program that reads the files inside its Drop, while the window's thread brings them.
    Target into(L"virtual", folder / L"1");
    App app(folder);
    app.items = several;
    app.chunkDelay = 40;
    app.run([&] {
      app.press();
      move(kOutside);
      require(into.reached(), "the drag did not reach the other program: " + app.stuck());
      require(app.requests == 0, "bytes were asked for while the pointer passed by");
      require(app.count("leave") == 0, "the picture was told that the pointer left while the button is held");
      Sleep(200);
      button(false);
      require(into.has(L"dropped.txt"), "the files were not dropped: " + app.told());
      require(app.over("grab-1 dropped"), "the drop was not told: " + app.told());
    });
    require(read(into.folder / L"dropped.txt") == expected(several), "other files arrived:\n" + read(into.folder / L"dropped.txt"));
    require(app.ups() == 1, "the picture was not told that the button is up, or twice: " + std::to_string(app.ups()));
    require(app.longest < 250, "the window stood still for " + std::to_string(app.longest) + " ms while the files were read");
    require(GetCapture() == nullptr && !DragOut::Active(), "the mouse stayed taken");
    std::cout << "read inside the drop: longest pause of the window " << app.longest << " ms\n";
  }
  std::weak_ptr<clip::PullOffer> listed, onDisk;
  {  // A program that takes only files that are on the disk, and asks for them as soon as the pointer is over it.
    Target into(L"real", folder / L"2");
    App app(folder);
    app.items = several;
    app.withReal = true;
    app.run([&] {
      app.press();
      move(kOutside);
      require(into.reached(), "the drag did not reach the other program: " + app.told());
      require(read(into.folder / L"entered.txt").find("no files") != std::string::npos && app.requests == 0, "real files were made for a pointer that only passes by");
      button(false);
      require(into.has(L"dropped.txt"), "the files were not dropped: " + app.told());
      require(app.over("grab-1 dropped"), "the drop was not told: " + app.told());
    });
    const auto got = read(into.folder / L"dropped.txt");
    require(got.find(" 1200 " + sha256(several[0].bytes)) != std::string::npos && got.find("folder folder") != std::string::npos && got.find("empty.txt 0 ") != std::string::npos, "other real files arrived:\n" + got);
    require(app.ups() == 1, "the picture was not told that the button is up");
    listed = app.offer;
    onDisk = app.real;
  }
  require(until([&] { return listed.expired() && onDisk.expired(); }), "the files of a drag that is over were kept");
  {  // Back over the picture with the button held: the desktop's own drag goes on there; then out again and dropped.
    Target into(L"virtual", folder / L"3");
    App app(folder);
    app.items = several;
    app.run([&] {
      app.press();
      move(kOutside);
      require(into.reached(), "the drag did not reach the other program: " + app.told());
      move(kInside);
      require(app.over("grab-1 back"), "the way back was not told: " + app.told());
      require(app.ups() == 0, "a button that is held was told as up");
      const auto before = app.get<size_t>([&] { return app.mouse.size(); });
      move({kInside.x + 40, kInside.y + 20});
      require(until([&] { return app.get<bool>([&] { return app.mouse.size() > before && app.mouse.back().second.x == kInside.x + 40 - 300 && app.mouse.back().second.y == kInside.y + 20 - 300; }); }), "the picture does not get the mouse again");
      require(app.get<bool>([&] { return app.held && app.invented.empty(); }), "the press does not go on in the picture: " + app.get<std::string>([&] { return app.invented; }));
      fs::remove(into.folder / L"entered.txt");
      move(kOutside);
      require(into.reached(), "the second way out did not become a drag: " + app.told());
      button(false);
      require(into.has(L"dropped.txt") && app.over("grab-2 dropped"), "the second way out was not dropped: " + app.told());
      require(until([&] { return app.count("leave") > 0; }), "the picture never heard that the pointer left: " + app.told());
    });
    require(read(into.folder / L"dropped.txt") == expected(several), "other files arrived the second time");
    require(app.ups() == 1, "the button was told wrongly");
  }
  {  // Let go of over the picture after a way out: the desktop's drop, not this PC's.
    Target into(L"virtual", folder / L"4");
    App app(folder);
    app.items = several;
    app.run([&] {
      app.press();
      move(kOutside);
      require(into.reached(), "the drag did not reach the other program: " + app.told());
      place(kInside.x + 10, kInside.y + 10);
      button(false);
      require(app.over("grab-1 back"), "the way back was not told: " + app.told());
      require(until([&] { return app.ups() == 1; }), "the picture was not told that the button is up: " + app.told());
      Sleep(100);
      require(app.ups() == 1, "the picture was told twice that the button is up");
      move(kOutside);
      require(until([&] { return app.count("leave") > 0; }), "the picture never heard that the pointer left: " + app.told());
    });
    const auto place = app.get<POINT>([&] { POINT at{}; for (const auto& event : app.mouse) if (event.first == WM_LBUTTONUP) at = event.second; return at; });
    require(place.x == kInside.x + 10 - 300 && place.y == kInside.y + 10 - 300, "the button went up at another place: " + std::to_string(place.x) + "," + std::to_string(place.y));
    require(!fs::exists(into.folder / L"dropped.txt") && app.requests == 0, "files were dropped on the way back");
  }
  for (const bool hook : {false, true}) {  // Escape, seen by Windows or only by the app's keyboard hook.
    Target into(L"virtual", folder / (hook ? L"6" : L"5"));
    App app(folder);
    app.items = several;
    app.run([&] {
      app.press();
      move(kOutside);
      require(into.reached(), "the drag did not reach the other program: " + app.told());
      const auto began = GetTickCount64();
      if (hook) multitap::drag_escaped = true;
      else { INPUT key[2]{}; key[0].type = key[1].type = INPUT_KEYBOARD; key[0].ki.wVk = key[1].ki.wVk = VK_ESCAPE; key[1].ki.dwFlags = KEYEVENTF_KEYUP; SendInput(1, key, sizeof(INPUT)); Sleep(80); SendInput(1, key + 1, sizeof(INPUT)); }
      require(app.over("grab-1 cancelled"), "Escape did not end the drag: " + app.told());
      std::cout << (hook ? "Escape of the hook" : "Escape of Windows") << " after " << GetTickCount64() - began << " ms\n";
      require(into.has(L"left.txt"), "the other program was not told that the drag is over");
      require(app.ups() == 0, "a button that is held was told as up");
      button(false);
      require(until([&] { return app.ups() == 1; }), "the button after Escape did not reach the picture");
    });
    require(!fs::exists(into.folder / L"dropped.txt") && app.requests == 0, "Escape dropped the files");
  }
  {  // Nothing there takes files.
    Target into(L"none", folder / L"7");
    App app(folder);
    app.items = several;
    app.run([&] {
      app.press();
      move(kOutside);
      require(into.reached(), "the drag did not reach the other program: " + app.told());
      button(false);
      require(app.over("grab-1 cancelled"), "a drop that nothing takes was not told: " + app.told());
      require(until([&] { return app.ups() == 1; }), "the picture was not told that the button is up");
    });
    require(app.requests == 0, "bytes were asked for without a drop");
  }
  for (const bool back : {false, true}) {  // A program that does not answer: the app goes on, and drags again.
    Target into(L"hung", folder / (back ? L"hung2" : L"hung1"));
    App app(folder);
    app.items = several;
    app.run([&] {
      app.press();
      move(kOutside);
      require(into.reached(), "the drag did not reach the other program: " + app.stuck());
      const auto began = GetTickCount64();
      if (back) move(kInside); else button(false);
      require(app.over(back ? "grab-1 back" : "grab-1 cancelled"), "the app waits for a program that does not answer: " + app.stuck());
      std::cout << "a program that does not answer, " << (back ? "back" : "let go of") << ": over after " << GetTickCount64() - began << " ms, longest pause of the window " << app.longest << " ms\n";
      require(!DragOut::Active(), "a drag that was given up counts as one");
      if (back) {
        require(app.ups() == 0, "a button that is held was told as up");
        const auto before = app.get<size_t>([&] { return app.mouse.size(); });
        move({kInside.x + 40, kInside.y + 20});
        require(until([&] { return app.get<bool>([&] { return app.mouse.size() > before && app.mouse.back().second.x == kInside.x + 40 - 300; }); }), "the picture does not get the mouse again: " + app.stuck());
        button(false);
        require(until([&] { return app.ups() == 1; }), "the button did not reach the picture");
      }
      require(until([&] { return app.ups() == 1; }), "the picture was not told that the button is up");
      Target next(L"virtual", folder / (back ? L"next2" : L"next1"), 20);
      app.press();
      move(kAbove);
      require(next.reached(), "no other drag after one that was given up: " + app.stuck());
      button(false);
      require(next.has(L"dropped.txt") && app.over("grab-2 dropped"), "the drag after one that was given up was not dropped: " + app.stuck());
      require(read(next.folder / L"dropped.txt") == expected(several), "other files arrived after a drag that was given up");
      require(until([&] { return app.ups() == 2; }), "the second press was told wrongly: " + app.told());
    });
    require(app.longest < 500, "the window stood still for " + std::to_string(app.longest) + " ms over a program that does not answer");
    require(!app.get<bool>([&] { return app.ended.size() != 2; }), "a drag that was given up was told again: " + app.told());
  }
  {  // A program that is still busy inside its Drop: the button is up at once, and more can be dragged meanwhile.
    Target into(L"slow", folder / L"slow"), next(L"virtual", folder / L"slow2", 20);
    App app(folder);
    app.items = several;
    app.run([&] {
      app.press();
      move(kOutside);
      require(into.reached(), "the drag did not reach the other program: " + app.stuck());
      button(false);
      require(into.has(L"dropping.txt"), "the files were not dropped: " + app.stuck());
      require(until([&] { return app.ups() == 1; }, 1000), "the picture waits for the other program to learn that the button is up: " + app.stuck());
      app.press();
      move(kAbove);
      require(next.reached(), "no other drag while a program reads: " + app.stuck());
      button(false);
      require(next.has(L"dropped.txt") && app.over("grab-2 dropped"), "the second drag was not dropped: " + app.stuck());
      require(!fs::exists(into.folder / L"dropped.txt"), "the first program was not busy any more");
      require(into.has(L"dropped.txt") && app.over("grab-1 dropped"), "the first drop was not told: " + app.stuck());
    });
    require(read(into.folder / L"dropped.txt") == expected(several) && read(next.folder / L"dropped.txt") == expected(several), "other files arrived in one of two programs");
    require(app.ups() == 2 && app.longest < 250, "two drops at a time: " + app.told());
  }
  for (const std::wstring mode : {L"bare", L"accepts"}) {  // Windows that know nothing of drags, or only of files on the disk.
    Target into(mode, folder / mode);
    App app(folder);
    app.items = several;
    app.run([&] {
      app.press();
      move(kOutside);
      require(until([] { return DragOut::Active(); }), "no drag began: " + app.stuck());
      Sleep(300);
      button(false);
      require(until([&] { return app.over("grab-1 cancelled"); }, 1), "a drag over a window that takes none did not end: " + app.stuck());
      require(until([&] { return app.ups() == 1; }), "the picture was not told that the button is up");
    });
    require(app.requests == 0, "bytes were asked for without a drop");
  }
  for (const bool drop : {false, true}) {  // A command window, whose program does not look after its window itself.
    STARTUPINFOW start{sizeof(start)};
    start.dwFlags = STARTF_USEPOSITION | STARTF_USESHOWWINDOW;
    start.wShowWindow = SW_SHOWNOACTIVATE;
    start.dwX = 640;
    start.dwY = 260;
    wchar_t title[] = L"drag-out-command", line[] = L"conhost.exe cmd.exe /k title drag-out-command";
    start.lpTitle = title;
    PROCESS_INFORMATION info{};
    require(CreateProcessW(nullptr, line, nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr, nullptr, &start, &info), "no command window");
    CloseHandle(info.hThread);
    HWND window = nullptr;
    // (Windows may put a word before the name, for an administrator's window for one.)
    const bool there = until([&] {
      window = nullptr;
      for (HWND next = nullptr; (next = FindWindowExW(nullptr, next, L"ConsoleWindowClass", nullptr)) != nullptr;) {
        wchar_t name[200]{};
        GetWindowTextW(next, name, 200);
        if (IsWindowVisible(next) && std::wcsstr(name, L"drag-out-command")) window = next;
      }
      return window != nullptr;
    }, 15000);
    // (It may take its place again once its program runs.)
    const bool placed = there && until([&] { SetWindowPos(window, HWND_TOPMOST, 640, 260, 500, 400, SWP_NOACTIVATE | SWP_SHOWWINDOW); Sleep(500); return WindowFromPoint(kOutside) == window; }, 15000);
    App app(folder);
    app.items = several;
    app.withReal = drop;
    std::exception_ptr failure;
    try {
      require(placed, there ? "the command window does not come to its place" : "the command window is not there");
      app.run([&] {
        app.press();
        move(kOutside);
        require(until([] { return DragOut::Active(); }), "no drag began: " + app.stuck());
        Sleep(300);
        button(false);
        require(until([&] { return app.get<bool>([&] { return !app.ended.empty(); }); }, 20000), "a drag over a command window did not end: " + app.stuck());
        require(until([&] { return app.ups() == 1; }), "the picture was not told that the button is up");
      });
      std::cout << "over a command window" << (drop ? ", real files" : "") << ": " << app.told() << "\n";
    } catch (...) { failure = std::current_exception(); }
    PostMessageW(window, WM_CLOSE, 0, 0);
    if (WaitForSingleObject(info.hProcess, 3000) != WAIT_OBJECT_0) TerminateProcess(info.hProcess, 1);
    CloseHandle(info.hProcess);
    if (failure) std::rethrow_exception(failure);
  }
  {  // The desktop's answer to "which files" comes late: the button is up before it.
    Target into(L"virtual", folder / L"8");
    App app(folder);
    app.items = several;
    app.listDelay = 3000;
    app.run([&] {
      app.press();
      move(kOutside);
      require(into.reached(), "a drag waited for its list: " + app.told());
      button(false);
      require(into.has(L"dropped.txt") && app.over("grab-1 dropped"), "a late list was not waited for: " + app.told());
    });
    require(read(into.folder / L"dropped.txt") == expected(several), "other files arrived after a late list");
  }
  for (const bool back : {false, true}) {  // The files cannot be listed: no drag here, and the desktop's own waits until the pointer is back.
    Target into(L"virtual", folder / (back ? L"9" : L"10"));
    App app(folder);
    app.items = several;
    app.unlisted = true;
    app.run([&] {
      app.press();
      move(kOutside);
      require(app.over("grab-1 held"), "a list that fails was not told: " + app.told());
      require(!DragOut::Active() && app.ups() == 0, "a button that is held was told as up: " + app.told());
      Sleep(100);
      require(app.count("outside") == 1 && app.count("inside") == 0, "the pointer was told again where it is: " + app.told());
      if (back) {
        app.unlisted = false;
        move(kInside);
        require(until([&] { return app.count("inside") == 1; }), "the way back was not told: " + app.told());
        move(kOutside);
        require(into.reached(), "the press cannot leave again: " + app.told());
        button(false);
        require(into.has(L"dropped.txt") && app.over("grab-2 dropped"), "the second way out was not dropped: " + app.told());
      } else {
        button(false);
      }
      require(until([&] { return app.ups() == 1; }), "the picture was not told that the button is up: " + app.told());
    });
    require(back || !fs::exists(into.folder / L"entered.txt"), "a drag without a list reached the other program");
    require(app.ups() == 1 && GetCapture() == nullptr, "the mouse stayed taken");
  }
  for (const bool real : {false, true}) {  // Into another desktop's window of the app: its session reads them, on a thread of its own.
    App app(folder);
    app.items = several;
    app.withReal = real;
    app.chunkDelay = 5;
    Other other(app, true, real ? 700 : kEdge);  // with and without another program's window between the two
    std::string got;
    app.run([&] {
      app.press();
      move(kOutside);
      require(until([&] { return other.asked > 0; }), "the drag did not reach the other desktop: " + app.stuck());
      Sleep(200);
      require(app.requests == 0 && DragOut::Active(), "bytes were asked for while the pointer passed by: " + app.told());
      button(false);
      require(until([&] { return other.taken > 0; }), "the files were not handed over: " + app.stuck());
      require(app.over("grab-1 dropped"), "the drop was not told: " + app.told());
      got = passedOn(other.files, several);
    });
    require(got == expected(several), "other files were passed on:\n" + got);
    require(other.paths == 0 && other.taken == 1 && app.ups() == 1 && app.longest < 250, "a drop on another desktop: " + app.told());
    require(GetCapture() == nullptr && !DragOut::Active(), "the mouse stayed taken");
    std::cout << "into another desktop's window" << (real ? ", with real files" : "") << ": longest pause of the window " << app.longest << " ms\n";
  }
  {  // Over the other desktop and back: the first one's own drag goes on. And let go of where the other one takes nothing.
    App app(folder);
    app.items = several;
    Other other(app), refuses(app, false, 700, 20);
    app.run([&] {
      app.press();
      move(kOutside);
      require(until([&] { return other.asked > 0; }), "the drag did not reach the other desktop: " + app.stuck());
      move(kInside);
      require(app.over("grab-1 back") && app.ups() == 0, "the way back was not told: " + app.told());
      require(until([&] { return other.left == 1; }), "the other desktop was not told that the files left");
      move(kAbove);
      require(until([&] { return refuses.asked > 0; }), "the drag did not reach the desktop that takes nothing: " + app.stuck());
      Sleep(100);
      button(false);
      require(app.over("grab-2 cancelled"), "a drop that nothing takes was not told: " + app.told());
      require(until([&] { return app.ups() == 1; }), "the picture was not told that the button is up");
    });
    require(!other.taken && !refuses.taken && refuses.left == 1 && app.requests == 0, "files were handed over that were not dropped: " + app.told());
  }
  {  // A window of the app that takes no files, over which a desktop's drag simply goes on.
    const HWND plain = beside(kEdge, 300);
    App app(folder);
    app.items = several;
    std::exception_ptr failure;
    try {
      app.run([&] {
        app.press();
        move(kOutside);
        Sleep(200);
        require(app.count("outside") == 0 && !DragOut::Active(), "a drag began over a window that takes no files: " + app.told());
        button(false);
        require(until([&] { return app.ups() == 1; }), "the picture was not told that the button is up");
      });
    } catch (...) { failure = std::current_exception(); }
    DestroyWindow(plain);
    if (failure) std::rethrow_exception(failure);
  }
  explorer(folder, L"explorer");
  std::error_code ignored;
  fs::remove_all(folder, ignored);
  OleUninitialize();
}
// A folder of File Explorer, which copies in the background after its Drop.
void explorer(const fs::path& folder, const std::wstring& name) {
  {
    const auto& several = ::several();
    const auto shown = folder / name;
    fs::create_directories(shown);
    SHELLEXECUTEINFOW open{sizeof(open)};
    open.lpVerb = L"open";
    const auto path = shown.wstring();
    open.lpFile = path.c_str();
    open.nShow = SW_SHOWNOACTIVATE;
    require(ShellExecuteExW(&open), "the folder does not open");
    HWND cabinet = nullptr;
    require(until([&] {
      struct Find { HWND found; const std::wstring* name; } find{nullptr, &name};
      EnumWindows([](HWND window, LPARAM data) -> BOOL {
        wchar_t type[64]{}, title[256]{};
        GetClassNameW(window, type, 64);
        GetWindowTextW(window, title, 256);
        if (IsWindowVisible(window) && std::wstring(type) == L"CabinetWClass" && std::wstring(title).find(*reinterpret_cast<Find*>(data)->name) != std::wstring::npos) { reinterpret_cast<Find*>(data)->found = window; return FALSE; }
        return TRUE;
      }, LPARAM(&find));
      cabinet = find.found;
      return cabinet != nullptr;
    }, 20000), "no window of File Explorer");
    // It takes the place its last window had once it is ready: moved until it stays.
    require(until([&] {
      SetWindowPos(cabinet, HWND_TOPMOST, 600, 100, 420, 600, SWP_NOACTIVATE | SWP_SHOWWINDOW);
      Sleep(1000);
      const HWND under = WindowFromPoint({860, 560});
      return under && GetAncestor(under, GA_ROOT) == cabinet;
    }, 15000), "the folder's window does not come to its place");
    Sleep(1000);
    const std::vector<Item> large{several[0], several[1], several[2], {L"big.bin", false, made(6'000'000, 3)}};
    App app(folder);
    app.items = large;
    app.run([&] {
      app.press();
      move({860, 560});
      Sleep(400);
      button(false);
      require(app.over("grab-1 dropped"), "File Explorer did not take the files: " + app.stuck());
      require(until([&] { std::error_code ignored; return fs::exists(shown / L"big.bin", ignored) && fs::file_size(shown / L"big.bin", ignored) == 6'000'000 && !app.get<bool>([&] { return app.offer->reading() && app.requests < 3; }); }, 30000), "the files did not arrive in the folder: " + app.told());
      Sleep(500);
    });
    for (const auto& item : large) {
      if (item.folder) { require(fs::is_directory(shown / item.name), "a folder is missing"); continue; }
      const auto bytes = read(shown / item.name);
      require(Bytes(bytes.begin(), bytes.end()) == item.bytes, "a file differs in the folder");
    }
    require(app.ups() == 1 && app.longest < 250, "the window stood still for " + std::to_string(app.longest) + " ms while File Explorer copied");
    std::cout << "File Explorer: longest pause of the window " << app.longest << " ms\n";
    PostMessageW(cabinet, WM_CLOSE, 0, 0);
    Sleep(500);
  }
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc == 5 && std::wstring(argv[1]) == L"target") return target(argv[2], argv[3], _wtoi(argv[4]));
  try {
    if (argc >= 2 && std::wstring(argv[1]) == L"live") {
      char* allowed = nullptr;
      size_t size = 0;
      _dupenv_s(&allowed, &size, "MULTITAP_THROWAWAY_MACHINE");
      const bool yes = allowed && std::string(allowed) == "yes";
      free(allowed);
      if (!yes) { std::cerr << "live moves the pointer of this desktop: MULTITAP_THROWAWAY_MACHINE=yes only on a machine made for tests\n"; return 2; }
      live(argc == 3 ? _wtoi(argv[2]) : 1);
    } else {
      require(SUCCEEDED(OleInitialize(nullptr)), "OLE");
      alone();
      OleUninitialize();
    }
    std::cout << "drag out: " << checks << " checks, 0 failures\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "drag out FAILED after " << checks << " checks: " << error.what() << '\n';
    return 1;
  }
}
