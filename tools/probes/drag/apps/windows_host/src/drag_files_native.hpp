#pragma once
// file-drag-v1, Windows side (drag_files.hpp has the rules and the frames).
//  * Catcher: a window of 32 by 32 pixels under the pointer, all but transparent, never active, registered for drops. A drag that
//    comes over it names its files; it never takes them. While it stands, it follows the pointer, so the button of a drag that went
//    on at the PC is let go of over it: that ends the drag here without moving or copying anything.
//  * helperEntry: `MultitapHost.exe --drag-files`, started by the service with the session user's own token, as Explorer runs.
//  * startChannel: the service's end of its pipes.
#include "drag_files.hpp"
#include "drive_winfsp_service.hpp"
#include <ole2.h>
#include <shellapi.h>
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")

namespace host::dragfiles {
// The files a drag carries, as the user of this session sees them. Nothing when it carries none (files inside a program or an archive
// have no paths, and a program that makes its files only when they are dropped names some that are not there yet).
inline Answer draggedFiles(IDataObject* data) {
  Answer none; none.kind = Answer::Kind::none;
  FORMATETC format{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}; STGMEDIUM medium{};
  if (!data || FAILED(data->GetData(&format, &medium))) return none;
  struct Release { STGMEDIUM* medium; ~Release() { ReleaseStgMedium(medium); } } release{&medium};
  if (medium.tymed != TYMED_HGLOBAL || !medium.hGlobal || GlobalSize(medium.hGlobal) < sizeof(DROPFILES)) return none;
  const auto drop = static_cast<HDROP>(medium.hGlobal); const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
  if (!count) return none;
  Answer answer; answer.kind = Answer::Kind::files; size_t bytes = 0; std::wstring text;
  for (UINT at = 0; at < count; ++at) {
    const UINT length = DragQueryFileW(drop, at, nullptr, 0);
    if (!length || length > 32767) return none;
    text.assign(size_t(length) + 1, L'\0');
    if (DragQueryFileW(drop, at, text.data(), length + 1) != length) return none;
    text.resize(length);
    if (!std::filesystem::path(text).is_absolute()) return none;
    if (!at && GetFileAttributesW(text.c_str()) == INVALID_FILE_ATTRIBUTES) return none;
    answer.paths.push_back(utf8(text)); bytes += answer.paths.back().size() + 1;
    if (bytes > maxAnswerBytes) return Answer{};
  }
  return answer;
}

class Catcher final : public IDropTarget {
 public:
  // `answer`: once for every ask().
  explicit Catcher(std::function<void(uint32_t, const Answer&)> answer) : answer_(std::move(answer)) {
    static const ATOM type = [] {
      WNDCLASSW value{}; value.lpfnWndProc = procedure; value.hInstance = GetModuleHandleW(nullptr); value.lpszClassName = L"Multitap.DragFiles.v1";
      return RegisterClassW(&value);
    }();
    if (type) window_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_NOACTIVATE, L"Multitap.DragFiles.v1", L"", WS_POPUP,
                                        0, 0, side, side, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window_) return;
    SetWindowLongPtrW(window_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    SetLayeredWindowAttributes(window_, 0, 1, LWA_ALPHA);
    registered_ = SUCCEEDED(RegisterDragDrop(window_, this));
  }
  ~Catcher() { if (window_) { if (registered_) RevokeDragDrop(window_); SetWindowLongPtrW(window_, GWLP_USERDATA, 0); DestroyWindow(window_); } }
  Catcher(const Catcher&) = delete;
  Catcher& operator=(const Catcher&) = delete;
  bool ready() const { return registered_; }
  // Whether its window stands under the pointer.
  bool standing() const { return state_ != State::away; }
  void ask(uint32_t number) {
    hide(); number_ = number;
    if (!registered_) { say(Answer{}); return; }
    state_ = State::asking; askedAt_ = GetTickCount64(); nudged_ = 0; follow(true);
  }
  void hide() { if (state_ != State::away) { state_ = State::away; ShowWindow(window_, SW_HIDE); } }
  // Every 15 ms while it stands.
  void tick() {
    if (state_ == State::away) return;
    const auto now = GetTickCount64();
    if (state_ == State::asking) {
      if (now - askedAt_ >= dragMs) { hide(); Answer none; none.kind = Answer::Kind::none; say(none); return; }
      follow(false);
      // A drag follows the mouse: a pointer that rests tells it nothing of the new window under it.
#ifndef MULTITAP_DRAG_NO_NUDGE
      if (now - askedAt_ >= 60) nudge();
#endif
      return;
    }
    // Every movement of a drag over it is told to it; without any, and with the button up, there is no drag.
    if (now - toldAt_ > 1000 && !(GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON) & 0x8000)) { hide(); return; }
    follow(false);
  }

  STDMETHODIMP QueryInterface(REFIID id, void** out) override {
    if (!out) return E_POINTER;
    if (id == __uuidof(IUnknown) || id == __uuidof(IDropTarget)) { *out = static_cast<IDropTarget*>(this); AddRef(); return S_OK; }
    *out = nullptr; return E_NOINTERFACE;
  }
  // The helper's only one lives as long as its message loop.
  STDMETHODIMP_(ULONG) AddRef() override { return ULONG(InterlockedIncrement(&refs_)); }
  STDMETHODIMP_(ULONG) Release() override { return ULONG(InterlockedDecrement(&refs_)); }
  STDMETHODIMP DragEnter(IDataObject* data, DWORD, POINTL, DWORD* effect) override {
    if (effect) *effect = DROPEFFECT_NONE;
    toldAt_ = GetTickCount64();
    if (state_ != State::asking) return S_OK;
    state_ = State::holding;
    Answer answer; try { answer = draggedFiles(data); } catch (...) {}
    // Nothing for the PC: the drag goes on here as if it had never been asked about.
    if (answer.kind != Answer::Kind::files) hide();
    toldAt_ = GetTickCount64(); say(answer); return S_OK;
  }
  STDMETHODIMP DragOver(DWORD, POINTL, DWORD* effect) override { if (effect) *effect = DROPEFFECT_NONE; toldAt_ = GetTickCount64(); return S_OK; }
  STDMETHODIMP DragLeave() override { over(); return S_OK; }
  STDMETHODIMP Drop(IDataObject*, DWORD, POINTL, DWORD* effect) override { if (effect) *effect = DROPEFFECT_NONE; hide(); return S_OK; }

 private:
  static constexpr int side = 32;
  enum class State { away, asking, holding };
  void say(const Answer& answer) { if (answer_) answer_(number_, answer); }
  // Away with it when the drag is over (the button was let go of over it, or Escape); one the pointer has only outrun comes over it again.
  void over() { POINT at{}; if (state_ == State::holding && GetCursorPos(&at) && WindowFromPoint(at) == window_) hide(); }
  void follow(bool show) {
    POINT at{}; if (!GetCursorPos(&at)) return;
    const bool moved = at.x != at_.x || at.y != at_.y;
    if (!show && !moved && WindowFromPoint(at) == window_) return;
    at_ = at;
    SetWindowPos(window_, HWND_TOPMOST, at.x - side / 2, at.y - side / 2, side, side, SWP_NOACTIVATE | (show ? SWP_SHOWWINDOW : 0));
  }
  // One pixel aside and back, never off the desktop.
  void nudge() {
    POINT at{}; if (nudged_ >= 12 || !GetCursorPos(&at)) return;
    const int aside = at.x > GetSystemMetrics(SM_XVIRTUALSCREEN) ? -1 : 1;
    SetCursorPos(at.x + (nudged_++ & 1 ? -aside : aside), at.y);
  }
  static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    // A drag keeps the mouse to itself: a button or a movement that comes here says that there is none.
    if (message == WM_LBUTTONDOWN || message == WM_LBUTTONUP || message == WM_RBUTTONDOWN || message == WM_MOUSEMOVE)
      if (auto* self = reinterpret_cast<Catcher*>(GetWindowLongPtrW(window, GWLP_USERDATA)); self && self->state_ == State::holding) self->hide();
    return DefWindowProcW(window, message, wparam, lparam);
  }
  std::function<void(uint32_t, const Answer&)> answer_; HWND window_ = nullptr; bool registered_ = false; LONG refs_ = 1;
  State state_ = State::away; uint32_t number_ = 0; int nudged_ = 0; POINT at_{}; uint64_t askedAt_ = 0, toldAt_ = 0;
};

// `--drag-files`: questions on stdin, answers on stdout; ends when stdin closes (the service ended it) or stdout breaks.
inline int helperEntry() {
  const HANDLE in = GetStdHandle(STD_INPUT_HANDLE), out = GetStdHandle(STD_OUTPUT_HANDLE);
  if (!in || in == INVALID_HANDLE_VALUE || !out || out == INVALID_HANDLE_VALUE) return ERROR_INVALID_HANDLE;
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  if (FAILED(OleInitialize(nullptr))) return ERROR_NOT_READY;
  struct Ole { ~Ole() { OleUninitialize(); } } ole;
  struct Shared { std::mutex mutex; std::deque<std::string> lines; bool ended = false; HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr); };
  // The reader waits in ReadFile for as long as the service lives: it is left to the end of the process.
  const auto shared = std::make_shared<Shared>(); if (!shared->wake) return ERROR_NOT_ENOUGH_MEMORY;
  std::thread([shared, in] {
    std::string line; char bytes[256]; DWORD count = 0;
    while (ReadFile(in, bytes, sizeof(bytes), &count, nullptr) && count) {
      for (DWORD at = 0; at < count; ++at) {
        if (bytes[at] != '\n') { if (line.size() < 64) line += bytes[at]; continue; }
        { std::lock_guard lock(shared->mutex); shared->lines.push_back(std::move(line)); } line.clear(); SetEvent(shared->wake);
      }
    }
    { std::lock_guard lock(shared->mutex); shared->ended = true; } SetEvent(shared->wake);
  }).detach();
  bool broken = false;
  Catcher catcher([&](uint32_t number, const Answer& answer) {
    const auto frame = answerFrame(number, answer);
    for (size_t at = 0; at < frame.size() && !broken;) { DWORD written = 0; if (!WriteFile(out, frame.data() + at, DWORD(frame.size() - at), &written, nullptr) || !written) broken = true; at += written; }
  });
  while (!broken) {
    MsgWaitForMultipleObjectsEx(1, &shared->wake, catcher.standing() ? 15 : INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    MSG message{}; while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&message); DispatchMessageW(&message); }
    for (;;) {
      std::string line;
      { std::lock_guard lock(shared->mutex); if (shared->lines.empty()) { if (shared->ended) { catcher.hide(); return 0; } break; } line = std::move(shared->lines.front()); shared->lines.pop_front(); }
      if (line == "e") catcher.hide();
      else if (const auto number = line.rfind("g ", 0) == 0 ? wholeNumber(line.substr(2), 999999999) : std::nullopt) catcher.ask(*number);
    }
    catcher.tick();
  }
  return 0;
}

class ProcessChannel final : public Channel {
 public:
  explicit ProcessChannel(std::unique_ptr<drive::fs::UserProcess> process) : process_(std::move(process)) {}
  ~ProcessChannel() override { try { process_->closeInput(); if (!process_->wait(500)) process_->terminate(); } catch (...) {} }
  bool say(const std::string& line) override { return process_->write({line.begin(), line.end()}); }
  std::optional<Answer> answer(uint32_t number, uint32_t timeoutMs) override {
    const auto deadline = GetTickCount64() + timeoutMs; std::vector<uint8_t> chunk(65536);
    for (;;) {
      while (auto taken = takeAnswer(bytes_)) if (taken->first == number) return std::move(taken->second);
      DWORD available = 0;
      if (!PeekNamedPipe(process_->fromChild.value, nullptr, 0, nullptr, &available, nullptr)) return std::nullopt;
      if (available) {
        const auto count = process_->read(chunk.data(), std::min<size_t>(available, chunk.size())); if (!count) return std::nullopt;
        bytes_.append(reinterpret_cast<const char*>(chunk.data()), count); continue;
      }
      if (WaitForSingleObject(process_->process.value, 0) == WAIT_OBJECT_0 || GetTickCount64() >= deadline) return std::nullopt;
      Sleep(5);
    }
  }
 private:
  std::unique_ptr<drive::fs::UserProcess> process_; std::string bytes_;
};
inline std::unique_ptr<Channel> startChannel(DWORD session) {
  return std::make_unique<ProcessChannel>(drive::fs::startUserProcess(session, L"--drag-files", service_workers::Role::dragFiles));
}
}  // namespace host::dragfiles
