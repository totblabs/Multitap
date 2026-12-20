// A file takes the same name in other letters, with and without Windows' 8.3 names: each rename by the app's own code or by MoveFileEx.
#include <windows.h>
#include <cstdio>
#include <string>
#include "drive_files_core.h"
static std::wstring dir; static bool shortNames = false;
static std::wstring names() { std::wstring out; WIN32_FIND_DATAW d; HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &d); do { if (d.cFileName[0] != L'.') { out += std::wstring(L" [") + d.cFileName + L"|" + d.cAlternateFileName + L"]"; if (d.cAlternateFileName[0]) shortNames = true; } } while (FindNextFileW(h, &d)); FindClose(h); return out; }
static void win(const std::wstring& a, const std::wstring& b, DWORD flags) { if (!MoveFileExW((dir + L"\\" + a).c_str(), (dir + L"\\" + b).c_str(), flags)) printf("move %lu\n", GetLastError()); }
static void ex(const std::wstring& a, const std::wstring& b, DWORD flags) {  // FileRenameInfoEx by handle
  HANDLE h = CreateFileW((dir + L"\\" + a).c_str(), DELETE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
  const auto to = dir + L"\\" + b; std::string s(sizeof(FILE_RENAME_INFO) + to.size() * 2 + 2, 0); auto* i = reinterpret_cast<FILE_RENAME_INFO*>(s.data()); i->Flags = flags; i->FileNameLength = DWORD(to.size() * 2); memcpy(i->FileName, to.data(), to.size() * 2);
  if (!SetFileInformationByHandle(h, FileRenameInfoEx, i, DWORD(s.size()))) printf("ex %lu\n", GetLastError()); CloseHandle(h);
}
int wmain(int, wchar_t** a) {
  dir = std::wstring(a[1]) + L"\\long"; CreateDirectoryW(dir.c_str(), nullptr); CloseHandle(CreateFileW((dir + L"\\a longer name here.text").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr)); printf("%ls\n8.3 names: %d\n", names().c_str(), shortNames);
  const struct { const wchar_t *before, *other, *after; } sets[] = {{L"a.txt", L"a.bak", L"A.TXT"}, {L"a longer name.text", L"a longer name.backup", L"A Longer Name.TEXT"}};
  int n = 0;
  for (const auto& set : sets) for (int first = 0; first < 2; ++first) for (int third = 0; third < 2; ++third) for (int last = 0; last < 7; ++last) {
    dir = std::wstring(a[1]) + L"\\f" + std::to_wstring(n++); CreateDirectoryW(dir.c_str(), nullptr); multitap::drive::Files f; f.Open("s", dir, false);
    f.Create("s", set.before, false, false); f.Create("s", L"~new.tmp", false, false);
    const auto app = [&](const std::wstring& x, const std::wstring& y, bool replace) { try { f.Rename("s", x, y, replace); } catch (const std::exception& e) { printf("%s\n", e.what()); } };
    if (first) { app(set.before, set.other, true); app(L"~new.tmp", set.before, false); } else if (!ReplaceFileW((dir + L"\\" + set.before).c_str(), (dir + L"\\~new.tmp").c_str(), (dir + L"\\" + set.other).c_str(), 0, nullptr, nullptr)) printf("replace %lu\n", GetLastError());
    if (third) app(set.other, set.before, true); else win(set.other, set.before, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED);
    if (last == 0) app(set.before, set.after, false);
    if (last == 1) win(set.before, set.after, MOVEFILE_COPY_ALLOWED);
    if (last == 2) ex(set.before, set.after, 0);
    if (last == 3) ex(set.before, set.after, 2);  // POSIX
    if (last == 4) { app(set.before, L"~between", false); app(L"~between", set.after, false); }
    if (last == 5) { app(set.before, set.after, false); app(set.before, set.after, false); }
    if (last == 6) app(set.before, set.after, true);
    static const char* ways[] = {"app", "MoveFileEx", "ex", "ex posix", "app twice over another name", "app, again", "app replace"};
    const auto got = names(); printf("%-8s %-8s %-30s %s %ls\n", first ? "app" : "Replace", third ? "app" : "move", ways[last], got.find(std::wstring(L"[") + set.after + L"|") != std::wstring::npos ? "ok  " : "OLD ", got.c_str());
  }
}
