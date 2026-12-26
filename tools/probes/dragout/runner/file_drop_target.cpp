#include "file_drop_target.h"
#include <shellapi.h>
#include <strsafe.h>
#include <wrl/client.h>
#include <atomic>
#include <optional>
#include <utility>
#include "drag_out_state.h"

namespace multitap {
namespace {
FORMATETC Global(CLIPFORMAT format) { return {format, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}; }
bool HasFiles(IDataObject* data) {
  auto format = Global(CF_HDROP);
  return data && data->QueryGetData(&format) == S_OK;
}
CLIPFORMAT DescriptionFormat() {
  static const auto format = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_DROPDESCRIPTION));
  return format;
}
// The words beside the pointer. The program the files come from draws them; one that does not know them shows its plain pointer.
void Describe(IDataObject* data, DROPIMAGETYPE image, const std::wstring& text, const std::wstring& name) {
  if (!data) return;
  const HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPDESCRIPTION));
  if (!memory) return;
  if (auto* description = static_cast<DROPDESCRIPTION*>(GlobalLock(memory))) {
    description->type = image;
    StringCchCopyW(description->szMessage, ARRAYSIZE(description->szMessage), text.c_str());
    StringCchCopyW(description->szInsert, ARRAYSIZE(description->szInsert), name.c_str());
    GlobalUnlock(memory);
    auto format = Global(DescriptionFormat());
    STGMEDIUM medium{};
    medium.tymed = TYMED_HGLOBAL;
    medium.hGlobal = memory;
    if (SUCCEEDED(data->SetData(&format, &medium, TRUE))) return;  // the data object owns it now
  }
  GlobalFree(memory);
}
}  // namespace

std::vector<std::filesystem::path> DroppedPaths(IDataObject* data, size_t most) {
  std::vector<std::filesystem::path> paths;
  if (!data) return paths;
  auto format = Global(CF_HDROP);
  STGMEDIUM medium{};
  if (FAILED(data->GetData(&format, &medium))) return paths;
  struct Release { STGMEDIUM* medium; ~Release() { ReleaseStgMedium(medium); } } release{&medium};
  if (medium.tymed != TYMED_HGLOBAL || !medium.hGlobal || GlobalSize(medium.hGlobal) < sizeof(DROPFILES)) return paths;
  const auto drop = static_cast<HDROP>(medium.hGlobal);
  const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
  if (!count || count > most) return paths;
  paths.reserve(count);
  std::wstring text;
  for (UINT at = 0; at < count; ++at) {
    const UINT length = DragQueryFileW(drop, at, nullptr, 0);
    if (!length || length > 32767) return {};
    text.assign(size_t(length) + 1, L'\0');
    if (DragQueryFileW(drop, at, text.data(), length + 1) != length) return {};
    text.resize(length);
    std::filesystem::path path(text);
    if (!path.is_absolute()) return {};
    paths.push_back(std::move(path));
  }
  return paths;
}

class FileDropTarget::Target final : public IDropTarget {
 public:
  Target(HWND window, HWND view, Hooks hooks, size_t most) : window_(window), view_(view), hooks_(std::move(hooks)), most_(most) {
    // Draws the picture of the dragged files over this window, as every other window does.
    CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&picture_));
  }
  // The window goes: a drag that is still over it gets no answers any more.
  void Close() {
    hooks_ = {};
    closed_ = true;
    if (data_ && picture_) picture_->DragLeave();
    Forget();
  }
  void Answer(FileDropAnswer answer) {
    asking_ = false;
    if (closed_ || !data_) { late_ = false; return; }
    // The answer to an earlier drag says nothing about this one.
    if (std::exchange(late_, false)) { if (movedSince_) Ask(); return; }
    if (!(answer == answer_) || !described_) {
      answer_ = std::move(answer);
      described_ = true;
      if (answer_.text.empty()) Describe(data_.Get(), DROPIMAGE_INVALID, {}, {});
      else Describe(data_.Get(), answer_.allowed ? DROPIMAGE_COPY : DROPIMAGE_NONE, answer_.text, answer_.name);
    }
    if (movedSince_) Ask();
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
    if (!out) return E_POINTER;
    if (id != IID_IUnknown && id != IID_IDropTarget) { *out = nullptr; return E_NOINTERFACE; }
    *out = static_cast<IDropTarget*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG left = --references_;
    if (!left) delete this;
    return left;
  }

  HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD, POINTL place, DWORD* effect) override {
    if (!effect) return E_POINTER;
    Forget();
    // (Asking `data` lets other calls in meanwhile: the window may be going, and its hooks with it. Nothing of the drag is kept then.)
    const auto ask = hooks_.dragged;
    auto dragged = ask ? ask(data) : Dragged{};
    const bool files = dragged.ours ? dragged.files != nullptr : HasFiles(data);
    if (closed_) { *effect = DROPEFFECT_NONE; return S_OK; }
    if (files) { data_ = data; files_ = std::move(dragged.files); }
    Moved(place);
    *effect = Effect(*effect);
    POINT screen{place.x, place.y};
    if (picture_) picture_->DragEnter(window_, data, &screen, *effect);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL place, DWORD* effect) override {
    if (!effect) return E_POINTER;
    Moved(place);
    *effect = Effect(*effect);
    POINT screen{place.x, place.y};
    if (picture_ && !closed_) picture_->DragOver(&screen, *effect);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE DragLeave() override {
    if (picture_) picture_->DragLeave();
    if (data_ && described_) Describe(data_.Get(), DROPIMAGE_INVALID, {}, {});
    Left();
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD, POINTL place, DWORD* effect) override {
    if (!effect) return E_POINTER;
    if (closed_) { *effect = DROPEFFECT_NONE; return S_OK; }
    *effect = Effect(*effect);
    POINT screen{place.x, place.y};
    if (picture_) picture_->Drop(data, &screen, *effect);
    // (That lets other calls in too.)
    if (closed_) { *effect = DROPEFFECT_NONE; return S_OK; }
    if (*effect == DROPEFFECT_COPY && files_) {
      ScreenToClient(view_, &screen);
      auto files = std::move(files_);
      const auto handed = hooks_.handed;
      Forget();
      if (handed) handed(screen, std::move(files));
      return S_OK;
    }
    std::vector<std::filesystem::path> paths;
    if (*effect == DROPEFFECT_COPY) paths = DroppedPaths(data, most_);
    if (paths.empty()) { *effect = DROPEFFECT_NONE; Left(); return S_OK; }
    ScreenToClient(view_, &screen);
    const auto dropped = hooks_.dropped;
    Forget();
    if (dropped) dropped(screen, std::move(paths));
    return S_OK;
  }

 private:
  // A copy or nothing: the files of this PC stay where they are, whatever keys are held.
  DWORD Effect(DWORD offered) const { return data_ && answer_.allowed && (offered & DROPEFFECT_COPY) ? DROPEFFECT_COPY : DROPEFFECT_NONE; }
  void Moved(POINTL place) {
    if (!data_) return;
    POINT now{place.x, place.y};
    ScreenToClient(view_, &now);
    // Windows calls while nothing moves too; the session is asked about places, and now and then again about the same one (what is at it
    // may have changed: a dialog opened, the desktop went away).
    const ULONGLONG tick = GetTickCount64();
    if (at_ && at_->x == now.x && at_->y == now.y && tick - askedAt_ < 250) return;
    at_ = now;
    movedSince_ = true;
    if (!asking_) Ask();
  }
  void Ask() {
    movedSince_ = false;
    if (!at_ || !hooks_.ask) return;
    asking_ = true;
    askedAt_ = GetTickCount64();
    hooks_.ask(*at_);
  }
  void Left() {
    const bool had = data_ != nullptr;
    const auto left = hooks_.left;
    Forget();
    if (had && left) left();
  }
  void Forget() { late_ = asking_; data_.Reset(); files_.reset(); at_.reset(); answer_ = {}; described_ = false; movedSince_ = false; askedAt_ = 0; }

  std::atomic<ULONG> references_{1};
  HWND window_, view_;
  Hooks hooks_;
  size_t most_;
  Microsoft::WRL::ComPtr<IDropTargetHelper> picture_;
  Microsoft::WRL::ComPtr<IDataObject> data_;
  std::shared_ptr<clipboard::PullOffer> files_;  // of another desktop's window (Hooks::dragged)
  std::optional<POINT> at_;
  FileDropAnswer answer_;
  ULONGLONG askedAt_ = 0;
  bool described_ = false, asking_ = false, late_ = false, movedSince_ = false, closed_ = false;
};

FileDropTarget::FileDropTarget(HWND window, HWND view, Hooks hooks, size_t most)
    : window_(window), target_(new Target(window, view, std::move(hooks), most)) {
  registered_ = SUCCEEDED(RegisterDragDrop(window, target_));
  if (registered_) SetPropW(window_, takes_files_property, HANDLE(1));
}
FileDropTarget::~FileDropTarget() {
  target_->Close();
  if (registered_) { RemovePropW(window_, takes_files_property); RevokeDragDrop(window_); }
  target_->Release();
}
bool FileDropTarget::registered() const { return registered_; }
void FileDropTarget::Answer(FileDropAnswer answer) { target_->Answer(std::move(answer)); }
IDropTarget* FileDropTarget::target() const { return target_; }
}  // namespace multitap
