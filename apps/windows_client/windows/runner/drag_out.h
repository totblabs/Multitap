#pragma once
#include <windows.h>
#include <objidl.h>
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include "pull.hpp"

// file-drag-v1: files dragged out of the picture of a desktop into another window of this PC (File Explorer, a mail, a browser).
// While a press that began in the picture is held, the window looks whether the pointer is over a window of somebody else's; the
// session (Dart) then asks the desktop what it is dragging, and when those are files Start() lets the same drag go on as one of
// Windows' own. Of this app's windows only one that shows another desktop is such a target (desktop-drag-v1, takes_files_property):
// over the others, where another monitor of the same desktop may be shown, the desktop's drag simply goes on. The drag runs on a
// thread of its own (StaLane): what takes the files may read them inside its drop, and their bytes come through the window's thread. OLE takes the mouse only for a thread that shares the input of the window where the button went
// down, so the two are attached to each other while the drag is over windows, not any longer once the button is up.
namespace multitap {
struct DragOutOffer {
  std::shared_ptr<clipboard::PullOffer> offer;
  // The same files with real paths too, for programs that take no others: a small set whose list is here, else null. They are read
  // from the desktop once `refuse` no longer says so: when the button was let go of, never for a pointer that only passes by.
  std::function<std::shared_ptr<clipboard::PullOffer>(std::function<bool()> refuse)> real;
};
// dropped: a program took them (and may still be reading). back: the pointer returned to the app, where the desktop's own drag
// goes on. cancelled: Escape, or nothing took them. held: it ended by itself (the files could not be listed, Windows gave no drag) and the
// button is still down: the desktop hears of it when the pointer is back over the app or the button is up.
enum class DragOutEnd { dropped, back, cancelled, held };

class DragOut {
 public:
  static constexpr UINT message = WM_APP + 194;
  static constexpr UINT_PTR timer = 19049;
  struct Hooks {
    // While a press is held: the pointer went over a window of another program or of another desktop, or came back.
    std::function<void(bool outside)> outside;
    std::function<void(const std::string& id, DragOutEnd end)> ended;
  };
  // Everything on the window's thread. `view` is the child window that has the mouse while a button is held in it.
  DragOut(HWND window, HWND view, Hooks hooks);
  ~DragOut();
  DragOut(const DragOut&) = delete;
  DragOut& operator=(const DragOut&) = delete;
  // The left button went down in the picture; Tick() looks at the pointer until it is up again or Disarm().
  void Arm();
  void Disarm();
  void Tick();
  // The press goes on as a drag of these files; hooks.ended follows, for files that were dropped once the program that took them has
  // answered. Otherwise why not: back (the pointer is over the app again), cancelled (the button is up) or held (another drag of this
  // window is under way).
  std::optional<DragOutEnd> Start(const std::string& id, DragOutOffer offer);
  // On `message`.
  void Finished();
  // A drag of this process is under way.
  static bool Active();
  // desktop-drag-v1: the drag of this app that brings `data` to one of its windows, and the window it began in; nothing for the files
  // of any other program. The files are handed over as the offer they are: this window's thread is the one their bytes come through,
  // so a drop there could never read them. On any thread that may call `data`.
  struct Origin { HWND window = nullptr; std::shared_ptr<clipboard::PullOffer> offer; };
  static std::optional<Origin> From(IDataObject* data);

 private:
  struct Run;
  class Source;
  static void Drag(const std::shared_ptr<Run>& run);
  void Watch();
  // The mouse is the window's again. let_go: the button is up, whatever it does by now.
  void Returned(bool let_go, DragOutEnd end);
  void Ended(const std::shared_ptr<Run>& run);
  // What a movement in the view says of the left button, put right after a drag.
  WPARAM Buttons(WPARAM wparam);
  // The press that became a drag of this PC goes on, outside or back in the view.
  bool Holds() const;
  static LRESULT CALLBACK ViewProcedure(HWND view, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR self);
  HWND window_, view_;
  Hooks hooks_;
  bool armed_ = false, outside_ = false, left_ = false;  // left_: the view was not told that the pointer left it
  bool up_ = false;  // the view has heard that the button is up, and of no press since
  bool dragged_ = false;  // the view's last press became a drag of this PC
  std::chrono::steady_clock::time_point held_{};  // when that press was last seen held, back in the view
  LPARAM last_ = 0;  // where the view last saw the pointer
  // The drag over other windows, and since when it should have ended.
  std::shared_ptr<Run> running_;
  std::optional<std::chrono::steady_clock::time_point> overdue_;
  // Let go of; what takes them has not answered yet.
  std::deque<std::shared_ptr<Run>> dropping_;
  // Drags whose files may still be read: a program that copies in the background reads through the thread of its drag.
  std::deque<std::shared_ptr<Run>> kept_;
};
}  // namespace multitap
