#pragma once
#include <windows.h>
#include <objidl.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// file-drop-v1: files dragged from this PC onto the picture of a desktop. Windows asks this window whether they may be dropped at each
// place and tells it when they are; the session (Dart) knows what the place is and what the desktop takes. Windows wants its answer at
// once and the session answers a message later, so the last answer stands: it is asked again whenever the pointer moved since.
namespace multitap::clipboard { class PullOffer; }
namespace multitap {
// What the session says about one place. `text` is shown beside the pointer, like File Explorer's own: "%1" in it is `name`.
struct FileDropAnswer {
  bool allowed = false;
  std::wstring text, name;
  bool operator==(const FileDropAnswer& other) const { return allowed == other.allowed && text == other.text && name == other.name; }
};
// The paths a data object carries as files of this PC (CF_HDROP); empty when there are none, or more than `most`.
std::vector<std::filesystem::path> DroppedPaths(IDataObject* data, size_t most);

class FileDropTarget {
 public:
  struct Dragged { bool ours = false; std::shared_ptr<clipboard::PullOffer> files; };
  struct Hooks {
    // The pointer is at this place of the view (physical pixels): the answer comes with Answer(), at any later moment.
    std::function<void(POINT)> ask;
    // The files left again, or were dropped where they may not be.
    std::function<void()> left;
    std::function<void(POINT, std::vector<std::filesystem::path>)> dropped;
    // desktop-drag-v1. Asked when a drag comes in: whether a desktop's window of this app dragged it out (DragOut::From), and its files;
    // none for this window's own, which it does not take. They are no files of this PC: they are handed on as the offer they are.
    std::function<Dragged(IDataObject*)> dragged;
    std::function<void(POINT, std::shared_ptr<clipboard::PullOffer>)> handed;
  };
  // `window` takes the files (its child windows with it), `view` is what places are measured in. On the window's thread, which has OLE.
  FileDropTarget(HWND window, HWND view, Hooks hooks, size_t most);
  ~FileDropTarget();
  FileDropTarget(const FileDropTarget&) = delete;
  FileDropTarget& operator=(const FileDropTarget&) = delete;
  // Whether Windows took the registration.
  bool registered() const;
  void Answer(FileDropAnswer answer);
  // Tests: what Windows talks to.
  IDropTarget* target() const;

 private:
  class Target;
  HWND window_;
  Target* target_;
  bool registered_ = false;
};
}  // namespace multitap
