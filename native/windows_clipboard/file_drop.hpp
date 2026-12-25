#pragma once
// file-drop-v1, the desktop's side: a data object is put down at a point of this desktop the way a drag of the mouse
// ends there, so whatever is under that point (a folder, the desktop, a program) takes it as an ordinary drop.
//
// OLE runs a drag only while a mouse button is held that was pressed in a window of the dragging thread: without one
// DoDragDrop never asks its source anything and never returns (measured on Windows Server 2022 and 2025). So the press
// lands on a small window of ours at the point, which then goes away; the button is let go of while OLE holds the
// mouse, which is how every drag ends. Nothing under the point sees a press or a release of its own.
#include <windows.h>
#include <ole2.h>
#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace multitap::clipboard {
enum class DropResult {
  taken,      // the target says it took it (a target that copies in the background is still reading, one that saves nothing never will)
  refused,    // nothing at the point takes it, or the point cannot be reached (another window lies above every window of ours)
  busy,       // somebody is using the mouse of this desktop: a button is held (a drag), or the pointer does not stay where it is put
  cancelled,  // `cancelled` said so, or Escape
  failed
};
struct DropHooks {
  // The drop is no longer wanted. Asked on the calling thread until the button is let go of.
  std::function<bool()> cancelled;
  // true: the pointer must stay where it is put from now on; false: it is free again (the button is up and OLE has seen it).
  // Every true is followed by a false. The false may come from another thread than the caller's.
  std::function<void(bool held)> pointer;
};

namespace drop_detail {
using Clock = std::chrono::steady_clock;
inline long long since(Clock::time_point start) { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count(); }

// How long a target is hovered before the button goes up: one that takes the drop gets a moment (it was entered and told
// about the position at least twice), one that says no gets longer, because some programs only decide after a while.
inline constexpr int hoverTakes = 60, hoverRefuses = 400, hoverLongest = 1500;
// The pointer stays held this long after the button went up when OLE does not come back (a program that hangs).
inline constexpr int heldAfterRelease = 500;

inline void button(bool down) {
  INPUT input{}; input.type = INPUT_MOUSE;
  // The logical left button, also on a desktop whose buttons are swapped (a stray right button would open a menu).
  const bool swapped = GetSystemMetrics(SM_SWAPBUTTON) != 0;
  input.mi.dwFlags = swapped ? (down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP) : (down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP);
  SendInput(1, &input, sizeof(input));
}
inline bool buttonHeld() {
  for (const int key : {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON}) if (GetAsyncKeyState(key) & 0x8000) return true;
  return false;
}
inline void pump(int milliseconds, const std::function<bool()>& done) {
  const auto start = Clock::now(); MSG message{};
  for (;;) {
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&message); DispatchMessageW(&message); }
    if (done()) return;
    const auto left = milliseconds - since(start);
    if (left <= 0) return;
    MsgWaitForMultipleObjectsEx(0, nullptr, DWORD(left < 10 ? left : 10), QS_ALLINPUT, MWMO_INPUTAVAILABLE);
  }
}

// The window that takes the press: 16 by 16 pixels around the point, all but transparent, never the foreground window.
class Grip {
 public:
  explicit Grip(POINT at) {
    static const ATOM type = [] {
      WNDCLASSW value{}; value.lpfnWndProc = procedure; value.hInstance = GetModuleHandleW(nullptr); value.lpszClassName = L"Multitap.FileDrop.v1";
      return RegisterClassW(&value);
    }();
    if (!type) return;
    window_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_NOACTIVATE, L"Multitap.FileDrop.v1", L"", WS_POPUP,
                              at.x - 8, at.y - 8, 16, 16, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window_) return;
    SetLayeredWindowAttributes(window_, 0, 1, LWA_ALPHA);
    SetWindowPos(window_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
  }
  ~Grip() { if (window_) DestroyWindow(window_); }
  Grip(const Grip&) = delete;
  Grip& operator=(const Grip&) = delete;
  // The window a press at `at` would go to is this one.
  bool under(POINT at) const { return window_ && WindowFromPoint(at) == window_; }
  bool pressed() const { return window_ && GetWindowLongPtrW(window_, GWLP_USERDATA) != 0; }
  void hide() { if (window_) ShowWindow(window_, SW_HIDE); }
 private:
  static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_LBUTTONDOWN) { SetWindowLongPtrW(window, GWLP_USERDATA, 1); return 0; }
    if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(window, message, wparam, lparam);
  }
  HWND window_ = nullptr;
};

class Source final : public IDropSource {
 public:
  explicit Source(std::function<bool()> cancelled) : cancelled_(std::move(cancelled)) {}
  std::atomic<int> feedbacks{0};
  std::atomic<DWORD> effect{DROPEFFECT_NONE};
  std::atomic<bool> dropped{false};
  STDMETHODIMP QueryInterface(REFIID id, void** out) override {
    if (!out) return E_POINTER;
    if (id == __uuidof(IUnknown) || id == __uuidof(IDropSource)) { *out = static_cast<IDropSource*>(this); AddRef(); return S_OK; }
    *out = nullptr; return E_NOINTERFACE;
  }
  // It lives on the stack of the drop and outlasts DoDragDrop, which is the only one that holds it.
  STDMETHODIMP_(ULONG) AddRef() override { return ULONG(InterlockedIncrement(&refs_)); }
  STDMETHODIMP_(ULONG) Release() override { return ULONG(InterlockedDecrement(&refs_)); }
  STDMETHODIMP QueryContinueDrag(BOOL escape, DWORD keys) override {
    if (escape || (cancelled_ && cancelled_())) return DRAGDROP_S_CANCEL;
    if (keys & (MK_LBUTTON | MK_RBUTTON)) return S_OK;
    dropped = true; return DRAGDROP_S_DROP;
  }
  STDMETHODIMP GiveFeedback(DWORD value) override {
    effect = value & ~DROPEFFECT_SCROLL; ++feedbacks; return DRAGDROP_S_USEDEFAULTCURSORS;
  }
 private:
  std::function<bool()> cancelled_; LONG refs_ = 1;
};

// The hand on the mouse while OLE runs the drag: OLE follows the mouse, so it moves by a pixel until the button goes up.
class Hand {
 public:
  Hand(Source& source, POINT at, std::function<void()> freed) : source_(source), at_(at), freed_(std::move(freed)), thread_([this] { run(); }) {}
  ~Hand() { ended_ = true; if (thread_.joinable()) thread_.join(); if (!released_) button(false); free(); }
 private:
  void free() { if (!freedAlready_) { freedAlready_ = true; if (freed_) freed_(); } }
  void run() {
    const auto start = Clock::now(); Clock::time_point up{};
    for (int step = 0; !ended_; ++step) {
      const auto hovered = since(start);
      if (!released_) {
        const bool told = source_.feedbacks >= 2;
        if ((told && hovered >= (source_.effect != DROPEFFECT_NONE ? hoverTakes : hoverRefuses)) || hovered >= hoverLongest) {
          SetCursorPos(at_.x, at_.y); button(false); released_ = true; up = Clock::now();
        } else SetCursorPos(at_.x + (step & 1), at_.y);
      } else if (source_.dropped || since(up) >= heldAfterRelease) free();
      Sleep(10);
    }
  }
  Source& source_; const POINT at_; std::function<void()> freed_; std::atomic<bool> ended_{false}, released_{false}; bool freedAlready_ = false;
  std::thread thread_;
};
}  // namespace drop_detail

// Puts `data` down at desktop pixel `at`, as a copy. The calling thread is an STA initialised with OleInitialize, and it keeps pumping
// messages afterwards: a target that copies in the background (Explorer) reads from `data` through it. Blocks until the target
// has taken the drop, which for a program that reads everything inside its Drop is as long as that takes.
inline DropResult dropAt(IDataObject* data, POINT at, const DropHooks& hooks = {}) {
  using namespace drop_detail;
  if (!data) return DropResult::failed;
  pump(300, [] { return !buttonHeld(); });
  if (buttonHeld()) return DropResult::busy;
  if (hooks.cancelled && hooks.cancelled()) return DropResult::cancelled;
  bool held = false;
  const auto hold = [&](bool on) { if (held != on) { held = on; if (hooks.pointer) hooks.pointer(on); } };
  struct Free { const std::function<void()> run; ~Free() { run(); } } finally{[&] { hold(false); }};
  hold(true);
  Grip grip(at);
  // The pointer must rest at the point before anything is pressed. Movements that were on their way when the hold began can pull it
  // away again (another process may put them in, a millisecond or two behind): it is put back until it has stayed for two looks in a row.
  if (!SetCursorPos(at.x, at.y)) return DropResult::failed;
  for (int look = 0, rested = 0; rested < 2; ++look) {
    pump(10, [] { return false; });
    if (hooks.cancelled && hooks.cancelled()) return DropResult::cancelled;
    POINT now{};
    if (GetCursorPos(&now) && now.x == at.x && now.y == at.y) { ++rested; continue; }
    rested = 0;
    if (look >= 30) {
      // A program may keep the pointer in its own window (a game): the place cannot be reached. Otherwise somebody moves it.
      RECT kept{}; return GetClipCursor(&kept) && !PtInRect(&kept, at) ? DropResult::refused : DropResult::busy;
    }
    if (!SetCursorPos(at.x, at.y)) return DropResult::failed;
  }
  // Some windows of Windows lie above every window of ours: no press then.
  if (!grip.under(at)) return DropResult::refused;
  button(true);
  pump(1000, [&] { return grip.pressed(); });
  if (!grip.pressed()) { button(false); return DropResult::refused; }
  grip.hide();
  Source source(hooks.cancelled); DWORD effect = DROPEFFECT_NONE; HRESULT result = E_FAIL;
  { Hand hand(source, at, [&] { hold(false); }); result = DoDragDrop(data, &source, DROPEFFECT_COPY, &effect); }
  if (result == DRAGDROP_S_CANCEL) return DropResult::cancelled;
  if (result != DRAGDROP_S_DROP) return DropResult::failed;
  return effect == DROPEFFECT_NONE ? DropResult::refused : DropResult::taken;
}
}  // namespace multitap::clipboard
