// Which time do virtual files (FileGroupDescriptorW + FileContents) get when the shell saves them? The shell's own drop target of a folder is
// given a data object in this process: no window, no pointer, no clipboard. One line for each way of telling the time.
//   cl /DNOMINMAX /DUNICODE /D_UNICODE /EHsc /O1 /std:c++17 /utf-8 /W4 /permissive- /MT times_probe.cpp ole32.lib shell32.lib shlwapi.lib user32.lib uuid.lib advapi32.lib
//   times_probe.exe <empty folder>
#include <windows.h>
#include <ole2.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>
namespace fs = std::filesystem;
static CLIPFORMAT fmt(const wchar_t* n) { return CLIPFORMAT(RegisterClipboardFormatW(n)); }
struct Way { const char* name; DWORD flags; bool statTimes; bool progress; int medium; bool async; bool folder; int zone = -1; };  // medium 0 stream, 1 memory; zone: ZoneIdentifier, -1 none
static FILETIME when(int which) { SYSTEMTIME s{2021, WORD(3 + which), 0, 4, 5, 6, 8, 0}; FILETIME f{}; SystemTimeToFileTime(&s, &f); return f; }  // 0 written, 1 created, 2 read
static std::string text(FILETIME f) { SYSTEMTIME s{}; FileTimeToSystemTime(&f, &s); char b[32]; sprintf_s(b, "%04d-%02d-%02d %02d:%02d:%02d", s.wYear, s.wMonth, s.wDay, s.wHour, s.wMinute, s.wSecond); return b; }
static std::atomic<int> stats{0};

class Stream final : public IStream {
 public:
  Stream(std::string body, bool times) : body_(std::move(body)), times_(times) {}
  STDMETHODIMP QueryInterface(REFIID id, void** out) override { if (id == IID_IUnknown || id == IID_ISequentialStream || id == IID_IStream) { *out = static_cast<IStream*>(this); AddRef(); return S_OK; } *out = nullptr; return E_NOINTERFACE; }
  STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
  STDMETHODIMP_(ULONG) Release() override { const long n = --refs_; if (!n) delete this; return n; }
  STDMETHODIMP Read(void* to, ULONG size, ULONG* got) override { const ULONG n = ULONG(std::min<size_t>(size, body_.size() - at_)); memcpy(to, body_.data() + at_, n); at_ += n; if (got) *got = n; return n == size ? S_OK : S_FALSE; }
  STDMETHODIMP Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }
  STDMETHODIMP Seek(LARGE_INTEGER by, DWORD from, ULARGE_INTEGER* now) override { const long long base = from == STREAM_SEEK_SET ? 0 : from == STREAM_SEEK_CUR ? (long long)at_ : (long long)body_.size(); at_ = size_t(base + by.QuadPart); if (now) now->QuadPart = at_; return S_OK; }
  STDMETHODIMP SetSize(ULARGE_INTEGER) override { return E_NOTIMPL; }
  STDMETHODIMP CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override { return E_NOTIMPL; }
  STDMETHODIMP Commit(DWORD) override { return S_OK; }
  STDMETHODIMP Revert() override { return S_OK; }
  STDMETHODIMP LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
  STDMETHODIMP UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
  STDMETHODIMP Stat(STATSTG* s, DWORD) override { ++stats; *s = {}; s->type = STGTY_STREAM; s->cbSize.QuadPart = body_.size(); s->grfMode = STGM_READ; if (times_) { s->mtime = when(0); s->ctime = when(1); s->atime = when(2); } return S_OK; }
  STDMETHODIMP Clone(IStream**) override { return E_NOTIMPL; }
 private:
  std::atomic<long> refs_{1}; std::string body_; bool times_; size_t at_ = 0;
};

class Data final : public IDataObject, public IDataObjectAsyncCapability {
 public:
  explicit Data(Way way) : way_(way) {}
  STDMETHODIMP QueryInterface(REFIID id, void** out) override { if (id == IID_IUnknown || id == IID_IDataObject) *out = static_cast<IDataObject*>(this); else if (way_.async && id == __uuidof(IDataObjectAsyncCapability)) *out = static_cast<IDataObjectAsyncCapability*>(this); else { *out = nullptr; return E_NOINTERFACE; } AddRef(); return S_OK; }
  STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
  STDMETHODIMP_(ULONG) Release() override { const long n = --refs_; if (!n) delete this; return n; }
  bool known(const FORMATETC* f) const { if (f->cfFormat == fmt(L"ZoneIdentifier")) return way_.zone >= 0 && (f->tymed & TYMED_HGLOBAL); return f->cfFormat == fmt(CFSTR_FILEDESCRIPTORW) || f->cfFormat == fmt(CFSTR_PREFERREDDROPEFFECT) ? (f->tymed & TYMED_HGLOBAL) != 0 : f->cfFormat == fmt(CFSTR_FILECONTENTS) && (f->tymed & DWORD(way_.medium ? TYMED_HGLOBAL : TYMED_ISTREAM)); }
  STDMETHODIMP QueryGetData(FORMATETC* f) override { return known(f) ? S_OK : DV_E_FORMATETC; }
  STDMETHODIMP GetData(FORMATETC* f, STGMEDIUM* m) override {
    if (!known(f)) return DV_E_FORMATETC;
    *m = {}; m->tymed = TYMED_HGLOBAL;
    const std::string body = "the content of the file";
    if (f->cfFormat == fmt(L"ZoneIdentifier")) { DWORD zone = DWORD(way_.zone); m->hGlobal = memory(&zone, sizeof zone); return S_OK; }
    if (f->cfFormat == fmt(CFSTR_PREFERREDDROPEFFECT)) { DWORD copy = DROPEFFECT_COPY; m->hGlobal = memory(&copy, sizeof copy); return S_OK; }
    if (f->cfFormat == fmt(CFSTR_FILEDESCRIPTORW)) {
      const UINT count = way_.folder ? 2 : 1; std::vector<BYTE> bytes(sizeof(UINT) + count * sizeof(FILEDESCRIPTORW)); auto* group = reinterpret_cast<FILEGROUPDESCRIPTORW*>(bytes.data()); group->cItems = count;
      for (UINT i = 0; i < count; ++i) {
        auto& d = group->fgd[i]; const bool dir = way_.folder && !i;
        d.dwFlags = way_.flags | FD_ATTRIBUTES | FD_UNICODE | (dir ? 0 : FD_FILESIZE) | (way_.progress ? FD_PROGRESSUI : 0); d.dwFileAttributes = dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
        d.ftLastWriteTime = when(0); d.ftCreationTime = when(1); d.ftLastAccessTime = when(2); d.nFileSizeLow = dir ? 0 : DWORD(body.size()); wcscpy_s(d.cFileName, dir ? L"sub" : way_.folder ? L"sub\\one.txt" : L"one.txt");
      }
      m->hGlobal = memory(bytes.data(), bytes.size()); return S_OK;
    }
    if (way_.medium) m->hGlobal = memory(body.data(), body.size());
    else { m->tymed = TYMED_ISTREAM; m->pstm = new Stream(body, way_.statTimes); }
    return S_OK;
  }
  STDMETHODIMP GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
  STDMETHODIMP GetCanonicalFormatEtc(FORMATETC*, FORMATETC* o) override { o->ptd = nullptr; return E_NOTIMPL; }
  STDMETHODIMP SetData(FORMATETC*, STGMEDIUM*, BOOL) override { return E_NOTIMPL; }
  STDMETHODIMP EnumFormatEtc(DWORD dir, IEnumFORMATETC** out) override {
    if (dir != DATADIR_GET) return E_NOTIMPL;
    FORMATETC f[] = {{fmt(CFSTR_FILEDESCRIPTORW), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}, {fmt(CFSTR_FILECONTENTS), nullptr, DVASPECT_CONTENT, -1, DWORD(way_.medium ? TYMED_HGLOBAL : TYMED_ISTREAM)}, {fmt(CFSTR_PREFERREDDROPEFFECT), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}, {fmt(L"ZoneIdentifier"), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}};
    return SHCreateStdEnumFmtEtc(way_.zone >= 0 ? 4 : 3, f, out);
  }
  STDMETHODIMP DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return OLE_E_ADVISENOTSUPPORTED; }
  STDMETHODIMP DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
  STDMETHODIMP EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }
  STDMETHODIMP SetAsyncMode(BOOL) override { return S_OK; }
  STDMETHODIMP GetAsyncMode(BOOL* on) override { *on = TRUE; return S_OK; }
  STDMETHODIMP StartOperation(IBindCtx*) override { operating = true; return S_OK; }
  STDMETHODIMP InOperation(BOOL* on) override { *on = operating; return S_OK; }
  STDMETHODIMP EndOperation(HRESULT, IBindCtx*, DWORD) override { operating = false; return S_OK; }
  std::atomic<bool> operating{false};
 private:
  static HGLOBAL memory(const void* data, size_t size) { HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, size); memcpy(GlobalLock(g), data, size); GlobalUnlock(g); return g; }
  std::atomic<long> refs_{1}; Way way_;
};

static std::string save(const fs::path& folder, const Way& way) {
  fs::create_directories(folder); stats = 0;
  IShellItem* item = nullptr; IShellFolder* shell = nullptr; IDropTarget* target = nullptr;
  HRESULT hr = SHCreateItemFromParsingName(folder.c_str(), nullptr, IID_PPV_ARGS(&item));
  if (SUCCEEDED(hr)) hr = item->BindToHandler(nullptr, BHID_SFObject, IID_PPV_ARGS(&shell));
  if (SUCCEEDED(hr)) hr = shell->CreateViewObject(nullptr, IID_PPV_ARGS(&target));
  if (FAILED(hr)) return "no drop target " + std::to_string(hr);
  auto* data = new Data(way); DWORD effect = DROPEFFECT_COPY; POINTL at{};
  hr = target->DragEnter(data, MK_LBUTTON, at, &effect); if (SUCCEEDED(hr)) { effect = DROPEFFECT_COPY; hr = target->Drop(data, MK_LBUTTON, at, &effect); }
  const fs::path file = folder / (way.folder ? L"sub\\one.txt" : L"one.txt"); const ULONGLONG end = GetTickCount64() + 8000; std::error_code e;
  do { MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m); Sleep(20); } while (GetTickCount64() < end && (data->operating || !fs::exists(file, e)));
  for (const ULONGLONG more = GetTickCount64() + 400; GetTickCount64() < more; Sleep(20)) { MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m); }
  WIN32_FILE_ATTRIBUTE_DATA a{}; const bool there = GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &a);
  std::string said = there ? "written " + text(a.ftLastWriteTime) + ", created " + text(a.ftCreationTime) + (CompareFileTime(&a.ftLastWriteTime, new FILETIME(when(0))) == 0 ? "  <- KEPT" : "") : "no file (" + std::to_string(hr) + ")";
  std::ifstream mark(file.wstring() + L":Zone.Identifier"); if (mark) { std::string line, all; while (std::getline(mark, line)) all += line + ' '; said += ", marked " + all; }
  data->Release(); target->Release(); shell->Release(); item->Release(); return said + ", " + std::to_string(stats) + " Stat";
}

int wmain(int argc, wchar_t** argv) {
  if (argc < 2) return 2;
  if (FAILED(OleInitialize(nullptr))) return 3;
  const DWORD w = FD_WRITESTIME, c = FD_CREATETIME, r = FD_ACCESSTIME;
  const Way ways[] = {
    {"as Multitap: FD_WRITESTIME, Stat has the time", w, true, false, 0, true, false}, {"the same, shell's progress", w, true, true, 0, true, false}, {"the same, not async", w, true, false, 0, false, false},
    {"the same, in a folder", w, true, false, 0, true, true}, {"FD_WRITESTIME only, Stat empty", w, false, false, 0, true, false}, {"written and created", w | c, true, false, 0, true, false},
    {"written, created and read", w | c | r, true, false, 0, true, false}, {"all three, Stat empty", w | c | r, false, false, 0, true, false}, {"no flag, Stat has the time", 0, true, false, 0, true, false},
    {"memory, FD_WRITESTIME", w, true, false, 1, true, false}, {"memory, all three", w | c | r, true, false, 1, true, false}, {"all three, shell's progress, in a folder", w | c | r, true, true, 0, true, true},
    {"as Multitap, zone 3", w, true, false, 0, true, false, 3}, {"as Multitap, zone 3, in a folder", w, true, false, 0, true, true, 3}, {"as Multitap, zone 3, shell's progress", w, true, true, 0, true, false, 3}, {"all three, zone 3", w | c | r, true, false, 0, true, false, 3},
    {"as Multitap, zone 1", w, true, false, 0, true, false, 1}, {"as Multitap, zone 2", w, true, false, 0, true, false, 2}, {"as Multitap, zone 0", w, true, false, 0, true, false, 0}};
  std::cout << "wanted: written " << text(when(0)) << ", created " << text(when(1)) << "\n";
  int n = 0; for (const auto& way : ways) std::cout << way.name << ": " << save(fs::path(argv[1]) / std::to_wstring(n++), way) << std::endl;
  return 0;
}
