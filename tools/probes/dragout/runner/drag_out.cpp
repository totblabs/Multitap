#include "drag_out.h"
#include <commctrl.h>
#include <ole2.h>
#include <windowsx.h>
#include <algorithm>
#include <map>
#include <mutex>
#include <utility>
#include "drag_out_state.h"
#include "sta_lane.hpp"

namespace multitap {
namespace {
// How long the drag waits for its list before it begins: with the list a small set can be given to programs that want real files.
constexpr std::chrono::milliseconds kListWait{400};
constexpr UINT kLook = 15;
// A drag that has not ended this long after it should have (the button is up, or the pointer is over the app again) stands in a
// program that does not answer, or was lost by Windows: the app goes on without it.
constexpr std::chrono::milliseconds kOverdue{3000};
// How long the view may be behind the button: its release is still among the messages.
constexpr std::chrono::milliseconds kBehind{500};
constexpr size_t kKept = clipboard::maxLiveDrops;
constexpr UINT_PTR kSubclass = 0x4d54;

// The button that drags, also for a mouse whose buttons are swapped.
bool ButtonHeld() { return (GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON) & 0x8000) != 0; }
// Whether the pointer is where the drag of `own` may leave its files: another program's window, or another desktop's of this app.
bool PointerOutside(HWND own) {
  POINT at{};
  if (!GetCursorPos(&at)) return false;
  // (The Console's picture is a window of the browser's process inside one of the app's.)
  const HWND under = WindowFromPoint(at), root = under ? GetAncestor(under, GA_ROOT) : nullptr;
  DWORD process = 0;
  if (!root || !GetWindowThreadProcessId(root, &process)) return false;
  return process != GetCurrentProcessId() || (root != own && GetPropW(root, takes_files_property));
}
// What the drags under way give, by the mark their data object carries (DragOut::From).
struct Origins {
  std::mutex mutex;
  std::map<uint64_t, DragOut::Origin> drags;
  uint64_t last = 0;
};
// Never destroyed: a drag that stands in a program that does not answer may still end while the app's process does.
Origins& origins() { static auto& all = *new Origins; return all; }
// Known by its mark while this lives.
class Marked {
 public:
  Marked(HWND window, const std::shared_ptr<clipboard::PullOffer>& offer) {
    auto& all = origins();
    std::lock_guard lock(all.mutex);
    mark_ = ++all.last;
    all.drags[mark_] = {window, offer};
    offer->mark(mark_);
  }
  ~Marked() { auto& all = origins(); std::lock_guard lock(all.mutex); all.drags.erase(mark_); }
  Marked(const Marked&) = delete;
  Marked& operator=(const Marked&) = delete;

 private:
  uint64_t mark_ = 0;
};
}  // namespace

struct DragOut::Run {
  std::string id;
  HWND window = nullptr;
  DWORD window_thread = 0;
  DragOutOffer source;
  std::shared_ptr<clipboard::StaLane> lane = std::make_shared<clipboard::StaLane>();
  std::atomic<bool> closing{false}, over{false}, counted{false};
  // Shared with the files this drag gives, which ask it (and must not hold the whole drag, whose files they are).
  const std::shared_ptr<std::atomic<bool>> let_go = std::make_shared<std::atomic<bool>>(false);
  std::atomic<DWORD> thread{0};
  std::atomic<DragOutEnd> end{DragOutEnd::cancelled};
  std::shared_ptr<clipboard::PullOffer> offer;  // what the drag gave (the drag's thread, then the window's once `over`)
  // It is over other windows, or no longer.
  void Count(bool on) {
    if (counted.exchange(on) != on) drags_under_way += on ? 1 : -1;
  }
};

class DragOut::Source final : public IDropSource {
 public:
  explicit Source(std::shared_ptr<Run> run) : run_(std::move(run)) { Attach(true); }
  bool back() const { return back_; }
  bool escaped() const { return escaped_; }
  void Attach(bool on) {
    if (on == attached_) return;
    if (AttachThreadInput(GetCurrentThreadId(), run_->window_thread, on)) attached_ = on;
  }
  bool attached() const { return attached_; }

  STDMETHODIMP QueryInterface(REFIID id, void** out) override {
    if (!out) return E_POINTER;
    if (id != IID_IUnknown && id != IID_IDropSource) { *out = nullptr; return E_NOINTERFACE; }
    *out = static_cast<IDropSource*>(this);
    AddRef();
    return S_OK;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++references_; }
  STDMETHODIMP_(ULONG) Release() override {
    const ULONG left = --references_;
    if (!left) delete this;
    return left;
  }
  STDMETHODIMP QueryContinueDrag(BOOL escape, DWORD keys) override {
    if (escape || drag_escaped || (GetAsyncKeyState(VK_ESCAPE) & 0x8000)) { escaped_ = true; return DRAGDROP_S_CANCEL; }
    if (run_->closing) return DRAGDROP_S_CANCEL;
    // Over the app the drag is the desktop's again, a button let go of there included.
    if (!PointerOutside(run_->window)) { back_ = true; return DRAGDROP_S_CANCEL; }
    if (keys & (MK_LBUTTON | MK_RBUTTON)) return S_OK;
    // What takes the files may keep this thread for as long as it reads: neither the window's own input nor the desktop, whose button
    // is up now too, waits for it.
    Attach(false);
    run_->Count(false);
    *run_->let_go = true;
    PostMessageW(run_->window, DragOut::message, 0, 0);
    return DRAGDROP_S_DROP;
  }
  STDMETHODIMP GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }

 private:
  ~Source() = default;
  std::shared_ptr<Run> run_;
  std::atomic<ULONG> references_{1};
  bool back_ = false, escaped_ = false, attached_ = false;
};

void DragOut::Drag(const std::shared_ptr<Run>& run) {
  auto end = DragOutEnd::held;
  try {
    auto offer = run->source.offer;
    run->offer = offer;
    run->thread = GetCurrentThreadId();
    const auto unlisted = offer->awaitList(kListWait);
    if (unlisted.empty() && run->source.real) {
      if (auto files = run->source.real([let_go = run->let_go] { return !let_go->load(); })) run->offer = offer = std::move(files);
    }
    if (!PointerOutside(run->window)) {
      end = DragOutEnd::back;
    } else if (!run->closing && (unlisted.empty() || unlisted == "clipboard_timeout") && ButtonHeld()) {
      auto* source = new Source(run);
      const Marked marked(run->window, offer);
      IDataObject* data = offer->dataObject();
      DWORD effect = DROPEFFECT_NONE;
      drag_escaped = false;
      run->Count(true);
      const HRESULT result = source->attached() ? DoDragDrop(data, source, DROPEFFECT_COPY, &effect) : E_FAIL;
      source->Attach(false);
      // A program that copies in the background may answer before it has decided; it is reading by then.
      if (source->back()) end = DragOutEnd::back;
      else if (source->escaped()) end = DragOutEnd::cancelled;
      else if (result == DRAGDROP_S_DROP && (effect != DROPEFFECT_NONE || offer->reading())) end = DragOutEnd::dropped;
      data->Release();
      source->Release();
    }
  } catch (...) {
  }
  if (end == DragOutEnd::held && (run->closing || *run->let_go || !ButtonHeld())) end = DragOutEnd::cancelled;
  run->Count(false);
  run->end = end;
  run->over = true;
  PostMessageW(run->window, DragOut::message, 0, 0);
}

DragOut::DragOut(HWND window, HWND view, Hooks hooks) : window_(window), view_(view), hooks_(std::move(hooks)) {
  SetWindowSubclass(view_, ViewProcedure, kSubclass, reinterpret_cast<DWORD_PTR>(this));
}
DragOut::~DragOut() {
  hooks_ = {};
  Disarm();
  RemoveWindowSubclass(view_, ViewProcedure, kSubclass);
  if (running_) {
    // One that stands in a program that does not answer would keep the input of every window of the app waiting for it.
    running_->closing = true;
    if (running_->thread) AttachThreadInput(running_->thread, running_->window_thread, FALSE);
    dropping_.push_back(std::exchange(running_, nullptr));
  }
  KillTimer(window_, timer);
  for (const auto& run : dropping_) { run->closing = true; run->Count(false); kept_.push_back(run); }
  for (const auto& run : kept_) run->lane->end();
  // (A program that still reads keeps its thread; it holds everything it needs itself. A drag that is not over may be in a call to
  // another window of this very thread, which cannot answer while it waits here: that one gets a moment only.)
  const auto now = std::chrono::steady_clock::now();
  const auto until = now + std::chrono::seconds(1), moment = now + std::chrono::milliseconds(150);
  for (const auto& run : kept_)
    run->lane->stop(std::chrono::duration_cast<std::chrono::milliseconds>((run->over ? until : moment) - std::chrono::steady_clock::now()));
}

bool DragOut::Active() { return drags_under_way > 0; }
std::optional<DragOut::Origin> DragOut::From(IDataObject* data) {
  const auto mark = clipboard::PullOffer::markOf(data);
  auto& all = origins();
  std::lock_guard lock(all.mutex);
  const auto found = mark ? all.drags.find(mark) : all.drags.end();
  return found == all.drags.end() ? std::nullopt : std::optional(found->second);
}

void DragOut::Arm() {
  if (running_) return;
  outside_ = false;
  armed_ = SetTimer(window_, timer, kLook, nullptr) != 0;
}
void DragOut::Disarm() {
  if (std::exchange(armed_, false) && !running_) KillTimer(window_, timer);
}
void DragOut::Tick() {
  if (running_) return Watch();
  if (!armed_) { KillTimer(window_, timer); return; }
  if (!ButtonHeld()) { Disarm(); return; }
  const bool outside = PointerOutside(window_);
  if (outside == outside_) return;
  outside_ = outside;
  if (hooks_.outside) hooks_.outside(outside);
}

void DragOut::Watch() {
  const auto now = std::chrono::steady_clock::now();
  const bool back = !PointerOutside(window_);
  // (What it became is on its way as a message.)
  if (*running_->let_go || running_->over || (ButtonHeld() && !back)) { overdue_.reset(); return; }
  if (!overdue_) overdue_ = now;
  if (now - *overdue_ < kOverdue) return;
  const auto run = std::exchange(running_, nullptr);
  run->closing = true;
  run->Count(false);
  // The window's input waits for a thread that shares it.
  if (run->thread) AttachThreadInput(run->thread, run->window_thread, FALSE);
  run->lane->stop(std::chrono::milliseconds(0));
  const auto end = back ? DragOutEnd::back : DragOutEnd::cancelled;
  Returned(false, end);
  if (hooks_.ended) hooks_.ended(run->id, end);
}

std::optional<DragOutEnd> DragOut::Start(const std::string& id, DragOutOffer offer) {
  if (running_ || !offer.offer) return ButtonHeld() ? DragOutEnd::held : DragOutEnd::cancelled;
  if (!PointerOutside(window_)) return DragOutEnd::back;
  if (!ButtonHeld()) return DragOutEnd::cancelled;
  auto run = std::make_shared<Run>();
  run->id = id;
  run->window = window_;
  run->window_thread = GetCurrentThreadId();
  run->source = std::move(offer);
  if (!SetTimer(window_, timer, kLook, nullptr)) return DragOutEnd::held;
  running_ = run;
  dragged_ = true;
  overdue_.reset();
  if (!run->lane->post([run] { Drag(run); })) { running_.reset(); return DragOutEnd::held; }
  return std::nullopt;
}

void DragOut::Finished() {
  // The drag no longer has the mouse. A program that reads the files inside its drop may take long: another drag can begin meanwhile.
  if (running_ && (*running_->let_go || running_->over)) {
    const auto run = std::exchange(running_, nullptr);
    dropping_.push_back(run);
    Returned(*run->let_go, run->over ? run->end.load() : DragOutEnd::dropped);
  }
  for (;;) {
    const auto over = std::find_if(dropping_.begin(), dropping_.end(), [](const auto& run) { return run->over.load(); });
    if (over == dropping_.end()) return;
    const auto run = *over;
    dropping_.erase(over);
    Ended(run);
  }
}

void DragOut::Returned(bool let_go, DragOutEnd end) {
  // The view never saw what became of its button: OLE had the mouse.
  if (!let_go && ButtonHeld()) {
    held_ = std::chrono::steady_clock::now();
    SetCapture(view_);
    if (end == DragOutEnd::back) Arm();
    // Looked for again until the pointer is back: only that is told (a pointer that already is, at once).
    if (end == DragOutEnd::held) { Arm(); outside_ = true; }
  } else {
    POINT at{};
    LPARAM place = last_;
    // In the picture the button was let go of where the pointer is; outside, where the desktop last saw it: its own drag ends there,
    // over the Host's window that takes nothing.
    if (end == DragOutEnd::back && GetCursorPos(&at) && ScreenToClient(view_, &at)) place = MAKELPARAM(at.x, at.y);
    PostMessageW(view_, WM_LBUTTONUP, 0, place);
    Disarm();
  }
}

void DragOut::Ended(const std::shared_ptr<Run>& run) {
  const auto end = run->end.load();
  if (end == DragOutEnd::dropped) {
    kept_.push_back(run);
    while (kept_.size() > kKept) {
      const auto idle = std::find_if(kept_.begin(), kept_.end(), [](const auto& old) { return !old->offer || !old->offer->reading(); });
      const auto gone = idle == kept_.end() ? kept_.begin() : idle;
      (*gone)->lane->stop(std::chrono::milliseconds(50));
      kept_.erase(gone);
    }
  } else {
    run->lane->stop(std::chrono::milliseconds(50));
  }
  if (hooks_.ended) hooks_.ended(run->id, end);
}

// Threads that share their input, and those that stop to, lose what Windows had noted of keys and buttons, and OLE keeps the release it
// saw for itself: until the next press a movement may call a held button up, or one that is up held. The view would make a release and a
// press of its own out of that, in the middle of the desktop's drag.
WPARAM DragOut::Buttons(WPARAM wparam) {
  const auto now = std::chrono::steady_clock::now();
  const bool held = ButtonHeld();
  if (up_) return held ? wparam : wparam & ~WPARAM(MK_LBUTTON);
  if (held) held_ = now;
  return now - held_ < kBehind ? wparam | MK_LBUTTON : wparam;
}

bool DragOut::Holds() const {
  return running_ || (dragged_ && !up_ && (ButtonHeld() || std::chrono::steady_clock::now() - held_ < kBehind));
}

LRESULT CALLBACK DragOut::ViewProcedure(HWND view, UINT what, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR data) {
  auto* self = reinterpret_cast<DragOut*>(data);
  if (what == WM_MOUSEMOVE || what == WM_LBUTTONDOWN) self->last_ = lparam;
  if (what == WM_LBUTTONDOWN || what == WM_LBUTTONDBLCLK) self->up_ = self->dragged_ = false;
  if (what == WM_MOUSEMOVE && self->dragged_) wparam = self->Buttons(wparam);
  const bool again = what == WM_LBUTTONUP && std::exchange(self->up_, true);
  // To the view the button is still held in it: a pointer that "left" ends that press, and every movement after it begins and ends one
  // more on the desktop. Windows tells of one the moment the pointer comes back, too. It is asked for again once the press is over.
  if (what == WM_MOUSELEAVE && self->Holds()) { self->left_ = true; return 0; }
  if (self->left_ && !self->Holds()) {
    self->left_ = false;
    TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, view, 0};
    if (what != WM_MOUSELEAVE) TrackMouseEvent(&track);
  }
  // The one Finished() told, and the real one, let go of as the drag ended.
  if (again) return 0;
  return DefSubclassProc(view, what, wparam, lparam);
}
}  // namespace multitap
