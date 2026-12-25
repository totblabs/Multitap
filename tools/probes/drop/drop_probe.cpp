// What the real Explorer does with virtual files (FileGroupDescriptorW + FileContents) dropped by a program: on a folder window and on the
// desktop, with the marks a data object can carry. It moves the pointer and presses the button, so only on a throw-away machine
// (a GitHub runner; on Windows 11 there the first-run questions must be closed before).
//   cl /DNOMINMAX /DUNICODE /D_UNICODE /EHsc /O1 /std:c++17 /utf-8 /W4 /permissive- /MT drop_probe.cpp /Fe:drop.exe user32.lib gdi32.lib ole32.lib shell32.lib shlwapi.lib uuid.lib advapi32.lib
//   drop.exe      every case in a process of its own, a table at the end, pictures of the failed ones in C:\drop-probe
// Found with it: DoDragDrop needs a button that was pressed in a window of the dragging thread (Server 2022 and 2025); UntrustedDragDrop = 3
// makes Explorer say "taken" and save nothing, its right value (0x180B) makes it ask about a website (also Windows 11).
#include <windows.h>
#include <ole2.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
static long long since(Clock::time_point t) { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count(); }
static CLIPFORMAT fmt(const wchar_t* n) { return CLIPFORMAT(RegisterClipboardFormatW(n)); }
struct File { std::wstring name; std::string body; };
static bool noProgress = false; static int zoneMark = -1, untrustedMark = -1; static bool privacy = false, strictSet = false;
static std::wstring formatName(CLIPFORMAT f) { wchar_t b[128]{}; if (!GetClipboardFormatNameW(f, b, 128)) return L"#" + std::to_wstring(f); return b; }
static std::string ascii(const std::wstring& w) { std::string s; for (wchar_t c : w) s += c < 128 ? char(c) : '?'; return s; }
static Clock::time_point began0 = Clock::now();
static void say(const std::string& what) { static std::mutex m; std::lock_guard l(m); std::cout << "    " << since(began0) << " ms: " << what << std::endl; }
static HGLOBAL global(const void* data, size_t size) { HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, size); memcpy(GlobalLock(g), data, size); GlobalUnlock(g); return g; }
class Data final : public IDataObject, public IDataObjectAsyncCapability {
 public:
  explicit Data(std::vector<File> f) : files(std::move(f)) {}
  std::vector<File> files; std::atomic<long> refs{1}; std::atomic<int> contents{0}, descriptors{0}; std::atomic<bool> operating{false}; std::atomic<int> began{0}, ended{0};
  STDMETHODIMP QueryInterface(REFIID id, void** out) override { if (id == IID_IUnknown || id == IID_IDataObject) *out = static_cast<IDataObject*>(this); else if (id == __uuidof(IDataObjectAsyncCapability)) *out = static_cast<IDataObjectAsyncCapability*>(this); else { *out = nullptr; return E_NOINTERFACE; } AddRef(); return S_OK; }
  STDMETHODIMP_(ULONG) AddRef() override { return ++refs; }
  STDMETHODIMP_(ULONG) Release() override { const long n = --refs; if (!n) delete this; return n; }
  bool marked(const FORMATETC* f) { return (zoneMark >= 0 && f->cfFormat == fmt(L"ZoneIdentifier")) || (untrustedMark >= 0 && f->cfFormat == fmt(L"UntrustedDragDrop")) || (privacy && (f->cfFormat == fmt(L"ExcludeClipboardContentFromMonitorProcessing") || f->cfFormat == fmt(L"CanIncludeInClipboardHistory") || f->cfFormat == fmt(L"CanUploadToCloudClipboard"))); }
  bool known(const FORMATETC* f) { return marked(f) ? (f->tymed & TYMED_HGLOBAL) != 0 : (f->cfFormat == fmt(CFSTR_FILEDESCRIPTORW) || f->cfFormat == fmt(CFSTR_PREFERREDDROPEFFECT)) ? (f->tymed & TYMED_HGLOBAL) != 0 : f->cfFormat == fmt(CFSTR_FILECONTENTS) && (f->tymed & TYMED_ISTREAM); }
  STDMETHODIMP QueryGetData(FORMATETC* f) override { return known(f) ? S_OK : DV_E_FORMATETC; }
  STDMETHODIMP GetData(FORMATETC* f, STGMEDIUM* m) override {
    if (f->cfFormat != fmt(CFSTR_FILECONTENTS)) say("GetData " + ascii(formatName(f->cfFormat)) + (known(f) ? "" : ": not here"));
    if (!known(f)) return DV_E_FORMATETC; *m = {}; m->tymed = TYMED_HGLOBAL;
    if (marked(f)) { DWORD v = f->cfFormat == fmt(L"ZoneIdentifier") ? DWORD(zoneMark) : f->cfFormat == fmt(L"UntrustedDragDrop") ? DWORD(untrustedMark) : 0; m->hGlobal = global(&v, sizeof v); return S_OK; }
    if (f->cfFormat == fmt(CFSTR_PREFERREDDROPEFFECT)) { DWORD copy = DROPEFFECT_COPY; m->hGlobal = global(&copy, sizeof copy); return S_OK; }
    if (f->cfFormat == fmt(CFSTR_FILEDESCRIPTORW)) { if (!descriptors) say("the list is read"); ++descriptors; std::vector<BYTE> b(sizeof(UINT) + files.size() * sizeof(FILEDESCRIPTORW)); auto* g = reinterpret_cast<FILEGROUPDESCRIPTORW*>(b.data()); g->cItems = UINT(files.size());
      for (size_t i = 0; i < files.size(); ++i) { auto& d = g->fgd[i]; d.dwFlags = FD_FILESIZE | FD_ATTRIBUTES | (noProgress ? 0 : FD_PROGRESSUI) | FD_UNICODE; d.dwFileAttributes = FILE_ATTRIBUTE_NORMAL; d.nFileSizeLow = DWORD(files[i].body.size()); wcscpy_s(d.cFileName, files[i].name.c_str()); }
      m->hGlobal = global(b.data(), b.size()); return S_OK; }
    if (f->lindex < 0 || size_t(f->lindex) >= files.size()) return DV_E_LINDEX; say("file " + std::to_string(f->lindex) + " is read"); ++contents; const auto& body = files[f->lindex].body; m->tymed = TYMED_ISTREAM; m->pstm = SHCreateMemStream(reinterpret_cast<const BYTE*>(body.data()), UINT(body.size())); return m->pstm ? S_OK : E_OUTOFMEMORY; }
  STDMETHODIMP GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
  STDMETHODIMP GetCanonicalFormatEtc(FORMATETC*, FORMATETC* o) override { o->ptd = nullptr; return E_NOTIMPL; }
  STDMETHODIMP SetData(FORMATETC* f, STGMEDIUM* m, BOOL release) override { const std::string n = ascii(formatName(f->cfFormat)); if (n != "DragWindow" && n != "DropDescription" && n != "IsShowingLayered" && n != "IsShowingText" && n != "UsingDefaultDragImage") { DWORD v = 0; if (m->tymed == TYMED_HGLOBAL && GlobalSize(m->hGlobal) >= 4) { v = *static_cast<DWORD*>(GlobalLock(m->hGlobal)); GlobalUnlock(m->hGlobal); } say("told " + n + " = " + std::to_string(v)); if (strictSet) return E_NOTIMPL; } if (release) ReleaseStgMedium(m); return S_OK; }
  STDMETHODIMP EnumFormatEtc(DWORD dir, IEnumFORMATETC** out) override { if (dir != DATADIR_GET) return E_NOTIMPL; std::vector<FORMATETC> f{{fmt(CFSTR_FILEDESCRIPTORW), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}, {fmt(CFSTR_FILECONTENTS), nullptr, DVASPECT_CONTENT, -1, TYMED_ISTREAM}, {fmt(CFSTR_PREFERREDDROPEFFECT), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}};
    for (const wchar_t* n : {L"ZoneIdentifier", L"UntrustedDragDrop", L"ExcludeClipboardContentFromMonitorProcessing", L"CanIncludeInClipboardHistory", L"CanUploadToCloudClipboard"}) { FORMATETC e{fmt(n), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}; if (marked(&e)) f.push_back(e); }
    return SHCreateStdEnumFmtEtc(UINT(f.size()), f.data(), out); }
  STDMETHODIMP DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return OLE_E_ADVISENOTSUPPORTED; }
  STDMETHODIMP DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
  STDMETHODIMP EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }
  STDMETHODIMP SetAsyncMode(BOOL) override { return S_OK; }
  STDMETHODIMP GetAsyncMode(BOOL* on) override { *on = TRUE; return S_OK; }
  STDMETHODIMP StartOperation(IBindCtx*) override { say("the target copies in the background"); operating = true; ++began; return S_OK; }
  STDMETHODIMP InOperation(BOOL* in) override { *in = operating; return S_OK; }
  STDMETHODIMP EndOperation(HRESULT hr, IBindCtx*, DWORD e) override { say("the target has finished, " + std::to_string(hr) + " effect " + std::to_string(e)); operating = false; ++ended; return S_OK; }
};
class Source final : public IDropSource {
 public:
  std::atomic<long> refs{1}; int asked = 0, needed = 1; DWORD lastKeys = 0, effect = 0; bool feedback = false;
  STDMETHODIMP QueryInterface(REFIID id, void** out) override { if (id == IID_IUnknown || id == IID_IDropSource) { *out = this; AddRef(); return S_OK; } *out = nullptr; return E_NOINTERFACE; }
  STDMETHODIMP_(ULONG) AddRef() override { return ++refs; }
  STDMETHODIMP_(ULONG) Release() override { return --refs; }
  STDMETHODIMP QueryContinueDrag(BOOL, DWORD keys) override { if (asked < 4) say("asked whether to go on, keys " + std::to_string(keys)); ++asked; lastKeys = keys; return asked >= needed ? DRAGDROP_S_DROP : S_OK; }
  STDMETHODIMP GiveFeedback(DWORD e) override { if (e != effect || !feedback) say("feedback " + std::to_string(e)); effect = e; feedback = true; return DRAGDROP_S_USEDEFAULTCURSORS; }
};
static void pump(int ms, const std::function<bool()>& done) { const auto start = Clock::now(); MSG m; while (since(start) < ms && !done()) { while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); } Sleep(5); } }
static void move(int x, int y) { INPUT i{}; i.type = INPUT_MOUSE; const int w = GetSystemMetrics(SM_CXVIRTUALSCREEN), h = GetSystemMetrics(SM_CYVIRTUALSCREEN); i.mi.dx = LONG((double(x - GetSystemMetrics(SM_XVIRTUALSCREEN)) + 0.5) * 65536 / w); i.mi.dy = LONG((double(y - GetSystemMetrics(SM_YVIRTUALSCREEN)) + 0.5) * 65536 / h); i.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK; SendInput(1, &i, sizeof i); }
static void button(bool down) { INPUT i{}; i.type = INPUT_MOUSE; i.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP; SendInput(1, &i, sizeof i); }
static std::string name(HWND w) { wchar_t c[128]{}; GetClassNameW(w, c, 128); std::string s; for (wchar_t* p = c; *p; ++p) s += char(*p); return s; }
static int levelOf(DWORD process) {
  HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process), t = nullptr; int level = -1; if (!p) return level;
  if (OpenProcessToken(p, TOKEN_QUERY, &t)) { BYTE b[256]{}; DWORD n = 0; if (GetTokenInformation(t, TokenIntegrityLevel, b, sizeof b, &n)) level = int(*GetSidSubAuthority(reinterpret_cast<TOKEN_MANDATORY_LABEL*>(b)->Label.Sid, 0)); CloseHandle(t); } CloseHandle(p); return level;
}
// how: 0 nothing but DoDragDrop, 1 a mouse move of one pixel while it runs, 2 a window of ours under the cursor takes a real press first
static bool drop(const char* where, int how, POINT at, const std::vector<File>& files, const std::function<bool()>& arrived) {
  move(at.x, at.y); Sleep(150); for (const wchar_t* console : {L"CASCADIA_HOSTING_WINDOW_CLASS", L"ConsoleWindowClass"}) for (int i = 0; i < 5; ++i) { HWND w = FindWindowExW(nullptr, nullptr, console, nullptr); while (w && !IsWindowVisible(w)) w = FindWindowExW(nullptr, w, console, nullptr); if (!w) break; ShowWindow(w, SW_HIDE); Sleep(100); } POINT now{}; GetCursorPos(&now); HWND under = WindowFromPoint(now);
  auto* data = new Data(files); Source source; source.needed = how == 0 ? 1 : 2; HWND own = nullptr;
  if (how == 2) { own = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_NOACTIVATE, L"STATIC", L"drag", WS_POPUP, now.x - 8, now.y - 8, 16, 16, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr); SetLayeredWindowAttributes(own, 0, 1, LWA_ALPHA); ShowWindow(own, SW_SHOWNOACTIVATE); pump(60, [] { return false; }); button(true); pump(60, [] { return false; }); ShowWindow(own, SW_HIDE); }
  std::atomic<bool> running{true};
  std::thread nudge([&] { if (how == 0) { Sleep(2500); if (running) { say("nothing happened for 2.5 s: moved by a pixel"); } } else Sleep(40); for (int i = 0; running && i < 400; ++i) { move(at.x + (i & 1), at.y); Sleep(20); } });
  say("DoDragDrop"); DWORD effect = 0; const auto start = Clock::now(); const HRESULT hr = DoDragDrop(data, &source, DROPEFFECT_COPY, &effect); say("DoDragDrop returned"); const auto took = since(start); running = false; nudge.join();
  if (how == 2) { button(false); }
  pump(8000, [&] { return arrived() && !data->operating; }); const bool ok = arrived();
  DWORD owner = 0; GetWindowThreadProcessId(under, &owner); std::cout << (ok ? "PASS " : "FAIL ") << where << " how=" << how << " under=" << name(under) << " level " << levelOf(owner) << " DoDragDrop=0x" << std::hex << (unsigned long)hr << std::dec << " effect=" << effect << " in " << took << " ms, asked " << source.asked << " keys " << source.lastKeys << " feedback " << source.effect << ", descriptor read " << data->descriptors << "x, contents " << data->contents << "x, async " << data->began << "/" << data->ended << ", all in " << since(start) << " ms, button now " << ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) << std::endl;
  if (own) DestroyWindow(own); data->Release(); return ok;
}
// Another process: a window that takes drops and writes what it got.
class Target final : public IDropTarget {
 public:
  fs::path out; std::atomic<long> refs{1}; bool takes = true; DWORD keys = 99;
  STDMETHODIMP QueryInterface(REFIID id, void** o) override { if (id == IID_IUnknown || id == IID_IDropTarget) { *o = this; AddRef(); return S_OK; } *o = nullptr; return E_NOINTERFACE; }
  STDMETHODIMP_(ULONG) AddRef() override { return ++refs; }
  STDMETHODIMP_(ULONG) Release() override { return --refs; }
  STDMETHODIMP DragEnter(IDataObject* d, DWORD, POINTL, DWORD* e) override { FORMATETC f{fmt(CFSTR_FILEDESCRIPTORW), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}; *e = takes && d->QueryGetData(&f) == S_OK ? DROPEFFECT_COPY : DROPEFFECT_NONE; return S_OK; }
  STDMETHODIMP DragOver(DWORD, POINTL, DWORD* e) override { *e = takes ? DROPEFFECT_COPY : DROPEFFECT_NONE; return S_OK; }
  STDMETHODIMP DragLeave() override { return S_OK; }
  STDMETHODIMP Drop(IDataObject* d, DWORD, POINTL, DWORD* e) override {
    FORMATETC f{fmt(CFSTR_FILECONTENTS), nullptr, DVASPECT_CONTENT, 0, TYMED_ISTREAM}; STGMEDIUM m{}; const HRESULT hr = d->GetData(&f, &m); std::string got; if (SUCCEEDED(hr)) { char b[4096]; ULONG n = 0; while (SUCCEEDED(m.pstm->Read(b, sizeof b, &n)) && n) got.append(b, n); ReleaseStgMedium(&m); }
    std::ofstream(out, std::ios::binary) << got; *e = DROPEFFECT_COPY; return S_OK; }
};
static int window(const fs::path& out, bool takes) {
  OleInitialize(nullptr); HWND w = CreateWindowExW(WS_EX_TOPMOST, L"STATIC", L"Drop target of another program", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 500, 300, 300, 200, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  Target target; target.out = out; target.takes = takes; const HRESULT hr = RegisterDragDrop(w, &target); std::cout << "target window 0x" << std::hex << (unsigned long)hr << std::dec << std::endl;
  MSG m; const auto start = Clock::now(); while (since(start) < 60000) { while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); } Sleep(5); } return 0;
}
static void picture(const fs::path& to) {
  const int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN); HDC screen = GetDC(nullptr), dc = CreateCompatibleDC(screen); HBITMAP bmp = CreateCompatibleBitmap(screen, w, h); HGDIOBJ old = SelectObject(dc, bmp); BitBlt(dc, 0, 0, w, h, screen, 0, 0, SRCCOPY | CAPTUREBLT); SelectObject(dc, old);
  BITMAPINFOHEADER i{sizeof i, w, -h, 1, 24, BI_RGB, 0, 0, 0, 0, 0}; std::vector<char> bits(size_t((w * 3 + 3) / 4 * 4) * h); GetDIBits(dc, bmp, 0, h, bits.data(), reinterpret_cast<BITMAPINFO*>(&i), DIB_RGB_COLORS);
  BITMAPFILEHEADER head{0x4d42, DWORD(sizeof head + sizeof i + bits.size()), 0, 0, DWORD(sizeof head + sizeof i)}; std::ofstream o(to, std::ios::binary); o.write(reinterpret_cast<char*>(&head), sizeof head); o.write(reinterpret_cast<char*>(&i), sizeof i); o.write(bits.data(), bits.size()); DeleteObject(bmp); DeleteDC(dc); ReleaseDC(nullptr, screen);
}
static const fs::path root = L"C:\\drop-probe";
static void windows() { EnumWindows([](HWND w, LPARAM) -> BOOL { if (!IsWindowVisible(w)) return TRUE; wchar_t t[200]{}; GetWindowTextW(w, t, 200); RECT r{}; GetWindowRect(w, &r); if (r.right > r.left) say("window " + name(w) + " '" + ascii(t) + "' " + std::to_string(r.left) + "," + std::to_string(r.top) + " " + std::to_string(r.right - r.left) + "x" + std::to_string(r.bottom - r.top)); return TRUE; }, 0); }
static std::string zoneOf(const fs::path& p) { std::ifstream f(p.wstring() + L":Zone.Identifier", std::ios::binary); if (!f) return "no mark"; std::string s((std::istreambuf_iterator<char>(f)), {}); for (char& c : s) if (c == '\r' || c == '\n') c = ' '; return s; }
static DWORD shellProcess() { DWORD id = 0; if (HWND w = GetShellWindow()) GetWindowThreadProcessId(w, &id); return id; }
// The shell as it runs on a desktop whose user is an administrator with account control on: without the administrator's rights, medium level,
// while this program (as the Host's worker) keeps them.
static HANDLE ordinary = nullptr;
static bool startOrdinary(std::wstring line) { STARTUPINFOW si{sizeof si}; PROCESS_INFORMATION pi{}; if (!CreateProcessAsUserW(ordinary, nullptr, line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) { say("explorer " + std::to_string(GetLastError())); return false; } CloseHandle(pi.hThread); CloseHandle(pi.hProcess); return true; }
static bool ordinaryShell() {
  HANDLE own = nullptr; if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ALL_ACCESS, &own)) return false;
  if (!CreateRestrictedToken(own, LUA_TOKEN, 0, nullptr, 0, nullptr, 0, nullptr, &ordinary)) { say("restricted token " + std::to_string(GetLastError())); return false; }
  BYTE sid[SECURITY_MAX_SID_SIZE]; DWORD size = sizeof sid; CreateWellKnownSid(WinMediumLabelSid, nullptr, sid, &size); TOKEN_MANDATORY_LABEL label{{sid, SE_GROUP_INTEGRITY}};
  if (!SetTokenInformation(ordinary, TokenIntegrityLevel, &label, sizeof label + GetLengthSid(sid))) { say("level " + std::to_string(GetLastError())); return false; }
  // What such a program makes belongs to the user, not to the administrators it is no longer one of.
  BYTE user[256]{}; DWORD got = 0; GetTokenInformation(own, TokenUser, user, sizeof user, &got); PSID who = reinterpret_cast<TOKEN_USER*>(user)->User.Sid; TOKEN_OWNER owner{who}; SetTokenInformation(ordinary, TokenOwner, &owner, sizeof owner);
  BYTE machine[SECURITY_MAX_SID_SIZE]; size = sizeof machine; CreateWellKnownSid(WinLocalSystemSid, nullptr, machine, &size); BYTE acl[1024]; InitializeAcl(reinterpret_cast<ACL*>(acl), sizeof acl, ACL_REVISION); AddAccessAllowedAce(reinterpret_cast<ACL*>(acl), ACL_REVISION, GENERIC_ALL, who); AddAccessAllowedAce(reinterpret_cast<ACL*>(acl), ACL_REVISION, GENERIC_ALL, machine);
  TOKEN_DEFAULT_DACL objects{reinterpret_cast<ACL*>(acl)}; if (!SetTokenInformation(ordinary, TokenDefaultDacl, &objects, sizeof objects)) say("default rights " + std::to_string(GetLastError()));
  // Windows would start the shell again by itself, with the rights of the whole sign-in.
  HKEY key = nullptr; const DWORD no = 0; if (!RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon", 0, KEY_SET_VALUE, &key)) { RegSetValueExW(key, L"AutoRestartShell", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&no), sizeof no); RegCloseKey(key); }
  system("taskkill /f /im explorer.exe"); Sleep(3000); if (shellProcess()) { say("a shell is back by itself, level " + std::to_string(levelOf(shellProcess()))); return false; }
  if (!startOrdinary(L"explorer.exe")) return false;
  for (int i = 0; i < 100 && !shellProcess(); ++i) Sleep(200); system("tasklist /v /fi \"imagename eq explorer.exe\"");
  Sleep(5000); const int level = levelOf(shellProcess()); say("the shell has level " + std::to_string(level) + ", this program " + std::to_string(levelOf(GetCurrentProcessId()))); if (level == -1) { picture(root / L"no-shell.bmp"); windows(); } return level == 0x2000;
}
static HWND explorer(const fs::path& folder) {
  if (ordinary) startOrdinary(L"explorer.exe \"" + folder.wstring() + L"\""); else ShellExecuteW(nullptr, L"explore", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  for (int i = 0; i < 150; ++i) { Sleep(100); struct S { std::wstring want; HWND found; } s{folder.filename().wstring(), nullptr};
    EnumWindows([](HWND w, LPARAM p) -> BOOL { auto* s = reinterpret_cast<S*>(p); wchar_t c[64]{}, t[256]{}; GetClassNameW(w, c, 64); GetWindowTextW(w, t, 256); if (IsWindowVisible(w) && !wcscmp(c, L"CabinetWClass") && std::wstring(t).find(s->want) != std::wstring::npos) { s->found = w; return FALSE; } return TRUE; }, LPARAM(&s));
    if (s.found) { Sleep(1500); return s.found; } } return nullptr;
}
static bool same(const fs::path& p, const std::string& body) { std::ifstream f(p, std::ios::binary); if (!f) return false; std::string s((std::istreambuf_iterator<char>(f)), {}); return s == body; }
static int one(const std::wstring& target, int how, const std::wstring& tag) {
  OleInitialize(nullptr); const std::string n = std::to_string(how); const std::wstring wn = std::to_wstring(how) + tag;
  if (target == L"folder") {
    HWND cabinet = FindWindowW(L"CabinetWClass", nullptr); if (!cabinet) { say("no folder window"); return 9; } SetWindowPos(cabinet, HWND_TOP, 40, 40, 900, 560, SWP_SHOWWINDOW); Sleep(400); RECT r{}; GetWindowRect(cabinet, &r);
    const std::string big(3 * 1024 * 1024 + 17, 'x'); const std::wstring a = L"가나다 " + wn + L".txt", b = L"big " + wn + L".bin"; const fs::path to = root / L"Folder window";
    const bool ok = drop("Explorer folder", how, {r.left + (r.right - r.left) * 3 / 4, r.top + (r.bottom - r.top) * 3 / 4}, {{a, "hello " + n}, {b, big}}, [&] { return same(to / a, "hello " + n) && same(to / b, big); }); say("mark of the web: " + zoneOf(to / b)); if (!ok) windows(); return ok ? 0 : 1; }
  if (target == L"desktop") { PWSTR d = nullptr; SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &d); const fs::path desktop = d; CoTaskMemFree(d); const std::wstring a = L"desk " + wn + L".txt";
    return drop("the desktop", how, {GetSystemMetrics(SM_CXSCREEN) - 60, GetSystemMetrics(SM_CYSCREEN) / 2 + 200}, {{a, "desk"}}, [&] { return same(desktop / a, "desk"); }) ? 0 : 1; }
  const bool takes = target == L"window"; const fs::path out = root / (target + wn + L".txt"); wchar_t self[MAX_PATH]; GetModuleFileNameW(nullptr, self, MAX_PATH);
  std::wstring line = L"\"" + std::wstring(self) + L"\" --window \"" + out.wstring() + L"\"" + (takes ? L"" : L" refuses"); STARTUPINFOW si{sizeof si}; PROCESS_INFORMATION pi{}; CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi); Sleep(1200);
  const bool ok = drop(takes ? "another program" : "a program that refuses", how, {640, 420}, {{L"one.txt", "window " + n}}, [&] { return same(out, "window " + n); }); TerminateProcess(pi.hProcess, 0); return ok ? 0 : 1;
}
int wmain(int argc, wchar_t** argv) {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); std::cout << std::unitbuf;
  if (argc > 2 && !wcscmp(argv[1], L"--window")) return window(argv[2], argc < 4);
  if (argc > 8 && !wcscmp(argv[1], L"--one")) { noProgress = _wtoi(argv[4]) != 0; zoneMark = _wtoi(argv[5]); untrustedMark = _wtoi(argv[6]); privacy = strictSet = _wtoi(argv[7]) != 0; return one(argv[2], _wtoi(argv[3]), argv[8]); }
  OleInitialize(nullptr); fs::remove_all(root); fs::create_directories(root / L"Folder window"); wchar_t self[MAX_PATH]; GetModuleFileNameW(nullptr, self, MAX_PATH);
  say("screen " + std::to_string(GetSystemMetrics(SM_CXSCREEN)) + "x" + std::to_string(GetSystemMetrics(SM_CYSCREEN)) + ", shell window " + (GetShellWindow() ? name(GetShellWindow()) : "none"));
  say(std::string("explorer window ") + (explorer(root / L"Folder window") ? "open" : "none")); picture(root / L"start.bmp"); std::string table;
  struct Case { const char* label; const wchar_t* target; int noProgress, zone, untrusted, rest; };
  // 6155 = URLACTION_SHELL_ENHANCED_DRAGDROP_SECURITY (0x180B); 3 = a zone where Windows wants an action, as the Host wrote it at first.
  const Case cases[]{{"plain", L"folder", 0, -1, -1, 0}, {"as fixed", L"folder", 1, 3, -1, 1}, {"untrusted 3", L"folder", 1, -1, 3, 0},
    {"as at first", L"folder", 1, 3, 3, 1}, {"desktop, as fixed", L"desktop", 1, 3, -1, 1}, {"desktop, as at first", L"desktop", 1, 3, 3, 1}};
  const int how = 2; int index = 0;
  const auto run = [&](const Case& c, const char* more) { ++index; const std::wstring target = std::wstring(c.target) + std::to_wstring(index) + L"-"; const std::string label = std::string(c.label) + more; say("== " + label);
    std::wstring line = L"\"" + std::wstring(self) + L"\" --one " + c.target + L" 2 " + std::to_wstring(c.noProgress) + L" " + std::to_wstring(c.zone) + L" " + std::to_wstring(c.untrusted) + L" " + std::to_wstring(c.rest) + L" -" + std::to_wstring(index); STARTUPINFOW si{sizeof si}; PROCESS_INFORMATION pi{}; CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi);
    std::string result; if (WaitForSingleObject(pi.hProcess, 20000) == WAIT_TIMEOUT) { picture(root / (std::wstring(target) + std::to_wstring(how) + L"-stuck.bmp")); TerminateProcess(pi.hProcess, 99); button(false); result = "STUCK"; }
    else { DWORD code = 0; GetExitCodeProcess(pi.hProcess, &code); result = code == 0 ? "PASS" : code == 1 ? "FAIL" : "exit " + std::to_string(code); if (code) picture(root / (std::wstring(target) + std::to_wstring(how) + L"-fail.bmp")); }
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess); table += "RESULT " + label + ": " + result + "\n"; Sleep(300); };
  for (const Case& c : cases) run(c, "");
  if (ordinaryShell()) { say(std::string("explorer window ") + (explorer(root / L"Folder window") ? "open" : "none")); for (const int i : {1, 4}) run(cases[i], ", ordinary shell"); }
  else table += "RESULT ordinary shell: none\n";
  std::cout << table << "(end)" << std::endl; return 0;
}
