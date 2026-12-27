// drive-v1 PC side (docs/drive-redirection.md): the client runner's drive file
// core in a temporary folder, without impersonation. Paths stay inside the
// share, links (junctions, symbolic links) are refused and never listed,
// every operation's semantics and read-only shares. Built by the Host CMake
// project (MultitapClientDriveFilesTest); never touches anything outside its
// own temporary folder.
#include <windows.h>
#include <winioctl.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <string>
#include <utility>
#include <vector>

#include "drive_files_core.h"

using multitap::drive::Away;
using multitap::drive::Change;
using multitap::drive::Entry;
using multitap::drive::Failure;
using multitap::drive::Files;
using multitap::drive::ShareBindings;

namespace {
int failures = 0, checks = 0;
void Check(bool ok, const char* what) {
  ++checks;
  if (!ok) {
    ++failures;
    std::printf("FAIL %s\n", what);
  }
}
std::string Code(const std::function<void()>& action) {
  try {
    action();
    return "ok";
  } catch (const Failure& failure) {
    if (GetEnvironmentVariableW(L"MULTITAP_DRIVE_TEST_VERBOSE", nullptr, 0)) std::printf("  native error: %lu\n", failure.win32());
    return failure.what();
  } catch (const std::exception& error) {
    return std::string("exception:") + error.what();
  }
}
void Expect(const char* what, const std::function<void()>& action, const char* code) {
  const auto got = Code(action);
  if (got != code) std::printf("  %s: expected %s, got %s\n", what, code, got.c_str());
  Check(got == code, what);
}
bool WriteFileText(const std::wstring& path, const std::string& text) {
  HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  DWORD written = 0;
  const bool ok = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) && written == text.size();
  CloseHandle(file);
  return ok;
}
std::string ReadFileText(const std::wstring& path) {
  HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return "<missing>";
  std::string out(4096, '\0');
  DWORD got = 0;
  ReadFile(file, out.data(), static_cast<DWORD>(out.size()), &got, nullptr);
  CloseHandle(file);
  out.resize(got);
  return out;
}
// A directory junction (mount point) without any privilege.
bool MakeJunction(const std::wstring& link, const std::wstring& target, bool existing = false) {
  if (!existing && !CreateDirectoryW(link.c_str(), nullptr)) return false;
  HANDLE handle = CreateFileW(link.c_str(), GENERIC_WRITE, existing ? FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE : 0, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (handle == INVALID_HANDLE_VALUE) return false;
  const std::wstring substitute = L"\\??\\" + target, print = target;
  const size_t path_bytes = (substitute.size() + 1 + print.size() + 1) * sizeof(wchar_t);
  std::vector<BYTE> buffer(16 + path_bytes, 0);
  auto put16 = [&](size_t at, size_t value) { buffer[at] = BYTE(value & 0xff); buffer[at + 1] = BYTE((value >> 8) & 0xff); };
  const DWORD tag = IO_REPARSE_TAG_MOUNT_POINT;
  memcpy(buffer.data(), &tag, 4);
  put16(4, 8 + path_bytes);                                     // ReparseDataLength
  put16(8, 0);                                                  // SubstituteNameOffset
  put16(10, substitute.size() * sizeof(wchar_t));               // SubstituteNameLength
  put16(12, (substitute.size() + 1) * sizeof(wchar_t));         // PrintNameOffset
  put16(14, print.size() * sizeof(wchar_t));                    // PrintNameLength
  memcpy(buffer.data() + 16, substitute.c_str(), substitute.size() * sizeof(wchar_t));
  memcpy(buffer.data() + 16 + (substitute.size() + 1) * sizeof(wchar_t), print.c_str(), print.size() * sizeof(wchar_t));
  DWORD returned = 0;
  const bool ok = DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, buffer.data(), static_cast<DWORD>(buffer.size()), nullptr, 0, &returned, nullptr) != FALSE;
  CloseHandle(handle);
  return ok;
}
bool Listed(const std::vector<Entry>& entries, const std::wstring& name) {
  for (const auto& entry : entries) if (entry.name == name) return true;
  return false;
}
bool ClearJunction(const std::wstring& path) {
  HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  BYTE request[8]{}; const DWORD tag = IO_REPARSE_TAG_MOUNT_POINT; memcpy(request, &tag, sizeof(tag)); DWORD got = 0;
  const bool ok = DeviceIoControl(file, FSCTL_DELETE_REPARSE_POINT, request, sizeof(request), nullptr, 0, &got, nullptr) != FALSE;
  CloseHandle(file); return ok;
}
// A folder on a device that can be pulled: the handles that were open then answer `error` for good, as Windows' do, and its path is
// gone until the device is back. A real one is not to be had here.
struct Stick {
  // Shared with the threads that look for the folder, which may end later than the test of it.
  struct State {
    DWORD error = ERROR_DEVICE_NOT_CONNECTED;
    bool away = false;
    std::set<HANDLE> dead;
    std::mutex mutex;
    std::vector<ULONGLONG> looks;  // when something looked for it
    std::vector<bool> asSomeone;   // and whether it did so for somebody (a thread token)
    HANDLE gate = nullptr;         // a look waits for this
  };
  std::wstring path, parked = path + L"-parked";
  std::shared_ptr<State> state = std::make_shared<State>();
  Files::Status status;

  explicit Stick(std::wstring at) : path(std::move(at)) { CreateDirectoryW(path.c_str(), nullptr); }
  std::shared_ptr<Files> Shared(bool readOnly, std::function<bool(HANDLE, FILE_ID_INFO&)> wideIdOf = {}) const {
    Away fixture;
    fixture.error = [stick = state](HANDLE handle) -> DWORD {
      if (stick->away) stick->dead.insert(handle);
      return stick->dead.count(handle) ? stick->error : 0;
    };
    fixture.looking = [stick = state] {
      HANDLE token = nullptr;
      const bool someone = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &token) != FALSE;
      if (someone) CloseHandle(token);
      {
        std::lock_guard lock(stick->mutex);
        stick->looks.push_back(GetTickCount64());
        stick->asSomeone.push_back(someone);
      }
      if (stick->gate) WaitForSingleObject(stick->gate, INFINITE);
    };
    auto opening = std::make_shared<Files>(std::function<void()>{}, std::move(wideIdOf), std::function<void()>{}, std::move(fixture));
    opening->Open("st", path, readOnly);
    return opening;
  }
  bool Pull() { state->away = true; return MoveFileW(path.c_str(), parked.c_str()) != FALSE; }
  bool Plug() { state->away = false; return MoveFileW(parked.c_str(), path.c_str()) != FALSE; }
  // Out and in again between two looks.
  bool Blink(Files& opening) { return Pull() && opening.StatusOf("st").offline && Plug(); }
  size_t Looks() { std::lock_guard lock(state->mutex); return state->looks.size(); }
  // What the channel does with each query, until the folder is back or the time is over.
  std::shared_ptr<Files> Asked(Files& opening, DWORD ms) {
    for (const auto until = GetTickCount64() + ms;;) {
      status = opening.StatusOf("st");
      if (auto back = opening.Back("st")) return back;
      if (GetTickCount64() >= until) return nullptr;
      Sleep(10);
    }
  }
};
bool SetCreated(const std::wstring& path, FILETIME* now, const FILETIME* then) {
  HANDLE folder = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (folder == INVALID_HANDLE_VALUE) return false;
  const bool ok = (!now || GetFileTime(folder, now, nullptr, nullptr)) && (!then || SetFileTime(folder, then, nullptr, nullptr));
  CloseHandle(folder);
  return ok;
}
void RemoveTree(const std::wstring& path) {
  const DWORD attributes = GetFileAttributesW(path.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES) return;
  if ((attributes & FILE_ATTRIBUTE_DIRECTORY) && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW((path + L"\\*").c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
      do {
        const std::wstring name = data.cFileName;
        if (name != L"." && name != L"..") RemoveTree(path + L"\\" + name);
      } while (FindNextFileW(find, &data));
      FindClose(find);
    }
    RemoveDirectoryW(path.c_str());
  } else if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
    RemoveDirectoryW(path.c_str());  // a junction: only the link
  } else {
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    DeleteFileW(path.c_str());
  }
}
}  // namespace

int main() {
  wchar_t temp[MAX_PATH]{};
  GetTempPathW(MAX_PATH, temp);
  const std::wstring base = std::wstring(temp) + L"multitap-drive-core-" + std::to_wstring(GetCurrentProcessId());
  RemoveTree(base);
  const std::wstring share = base + L"\\share", outside = base + L"\\outside";
  CreateDirectoryW(base.c_str(), nullptr);
  CreateDirectoryW(share.c_str(), nullptr);
  CreateDirectoryW(outside.c_str(), nullptr);
  CreateDirectoryW((share + L"\\sub").c_str(), nullptr);
  Check(WriteFileText(share + L"\\a.txt", "hello"), "fixture a.txt");
  Check(WriteFileText(share + L"\\sub\\b.bin", "bee"), "fixture b.bin");
  Check(WriteFileText(outside + L"\\secret.txt", "secret"), "fixture secret");
  const bool junction = MakeJunction(share + L"\\link", outside);
  Check(junction, "fixture junction (FSCTL_SET_REPARSE_POINT)");
  const bool symlink = CreateSymbolicLinkW((share + L"\\slink.txt").c_str(), (outside + L"\\secret.txt").c_str(), SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE) != FALSE;
  if (!symlink) std::printf("note: symbolic links unavailable (no privilege/developer mode); junction checks still run\n");

  Files files;
  std::wstring label;
  Expect("open share", [&] { label = files.Open("s1", share, false); }, "ok");
  Check(label == L"share", "open returns the folder name as label");
  Expect("open a file is refused", [&] { files.Open("bad", share + L"\\a.txt", false); }, "drive_not_directory");
  Expect("open a relative path is refused", [&] { files.Open("bad", L"share", false); }, "drive_invalid_path");
  Expect("open an invalid share id", [&] { files.Open("a b", share, false); }, "drive_invalid_path");
  Expect("unknown share", [&] { files.Stat("nope", L""); }, "drive_share_unknown");

  // stat / list
  Entry root;
  Expect("stat root", [&] { root = files.Stat("s1", L""); }, "ok");
  Check(root.dir && root.name.empty() && root.hasSpace && root.free <= root.total && root.total > 0, "root is a directory with space");
  Entry a;
  Expect("stat a.txt", [&] { a = files.Stat("s1", L"a.txt"); }, "ok");
  Check(!a.dir && a.size == 5 && a.name == L"a.txt" && a.modified > 0, "a.txt entry");
  std::vector<Entry> listed;
  Expect("list root", [&] { listed = files.List("s1", L""); }, "ok");
  Check(Listed(listed, L"a.txt") && Listed(listed, L"sub"), "list has files and folders");
  Check(!Listed(listed, L"link") && !Listed(listed, L"slink.txt"), "links are never listed");
  Expect("list a file", [&] { files.List("s1", L"a.txt"); }, "drive_not_directory");
  Expect("list missing", [&] { files.List("s1", L"missing"); }, "drive_not_found");
  // A failed open carries its Win32 error for the diagnostics (0 when none).
  try {
    files.Open("s9", L"C:\\multitap-no-such-folder-\\x", false);
    Check(false, "open of a missing folder fails");
  } catch (const Failure& failure) {
    Check(std::string(failure.what()) == "drive_not_found" && (failure.win32() == ERROR_PATH_NOT_FOUND || failure.win32() == ERROR_FILE_NOT_FOUND), "open failure carries the Win32 error");
  }

  // path validation (no escape, no Windows path syntax, no device names)
  for (const auto* bad : {L"..", L"a/../a.txt", L"./a.txt", L"sub\\b.bin", L"C:", L"C:/Windows", L"/a.txt", L"a.txt/", L"sub//b.bin",
                          L"CON", L"con.txt", L"NUL.tar.gz", L"COM1", L"lpt9.log", L"a.", L"a ", L"a:b", L"a*", L"a?b", L"\\\\server\\share"}) {
    const auto got = Code([&] { files.Stat("s1", bad); });
    Check(got == "drive_invalid_path", "invalid path refused");
    if (got != "drive_invalid_path") std::printf("  path %ls -> %s\n", bad, got.c_str());
  }
  std::wstring deep;
  for (int i = 0; i < 65; ++i) deep += (i ? L"/" : L"") + std::wstring(L"d");
  Expect("depth 65 refused", [&] { files.Stat("s1", deep); }, "drive_invalid_path");

  // links below the root are refused for every operation
  if (junction) {
    Expect("stat through junction", [&] { files.Stat("s1", L"link"); }, "drive_link_refused");
    Expect("read through junction", [&] { files.Read("s1", L"link/secret.txt", 0, 10); }, "drive_link_refused");
    Expect("list junction", [&] { files.List("s1", L"link"); }, "drive_link_refused");
    const std::string data = "x";
    Expect("write through junction", [&] { files.Write("s1", L"link/new.txt", 0, reinterpret_cast<const uint8_t*>(data.data()), 1, true); }, "drive_link_refused");
    Expect("create through junction", [&] { files.Create("s1", L"link/d", true, false); }, "drive_link_refused");
    Expect("rename into junction", [&] { files.Rename("s1", L"a.txt", L"link/a.txt", false); }, "drive_link_refused");
    Expect("delete junction", [&] { files.Delete("s1", L"link"); }, "drive_link_refused");
    Expect("touch through junction", [&] { files.Touch("s1", L"link/secret.txt", Change{0}); }, "drive_link_refused");
    Check(GetFileAttributesW((outside + L"\\new.txt").c_str()) == INVALID_FILE_ATTRIBUTES, "nothing was written outside");
    Check(GetFileAttributesW((outside + L"\\d").c_str()) == INVALID_FILE_ATTRIBUTES, "nothing was created outside");
    Check(ReadFileText(outside + L"\\secret.txt") == "secret", "outside file untouched");
  }
  if (symlink) {
    Expect("read symlink", [&] { files.Read("s1", L"slink.txt", 0, 10); }, "drive_link_refused");
    Expect("stat symlink", [&] { files.Stat("s1", L"slink.txt"); }, "drive_link_refused");
  }

  // read
  std::vector<uint8_t> bytes;
  Expect("read whole", [&] { bytes = files.Read("s1", L"a.txt", 0, 100); }, "ok");
  Check(std::string(bytes.begin(), bytes.end()) == "hello", "read content");
  Expect("read range", [&] { bytes = files.Read("s1", L"a.txt", 1, 2); }, "ok");
  Check(std::string(bytes.begin(), bytes.end()) == "el", "read range content");
  Expect("read past end", [&] { bytes = files.Read("s1", L"a.txt", 50, 10); }, "ok");
  Check(bytes.empty(), "read past end is empty");
  Expect("read a folder", [&] { files.Read("s1", L"sub", 0, 10); }, "drive_is_directory");
  Expect("read missing", [&] { files.Read("s1", L"nope.txt", 0, 10); }, "drive_not_found");
  Expect("read zero length", [&] { files.Read("s1", L"a.txt", 0, 0); }, "drive_invalid_path");
  Expect("read over chunk", [&] { files.Read("s1", L"a.txt", 0, 262145); }, "drive_invalid_path");

  // write
  const auto write = [&](const wchar_t* path, uint64_t offset, const std::string& text, bool truncate) {
    files.Write("s1", path, offset, reinterpret_cast<const uint8_t*>(text.data()), text.size(), truncate);
  };
  Expect("write creates", [&] { write(L"new.txt", 0, "abc", true); }, "ok");
  Expect("write appends at offset", [&] { write(L"new.txt", 3, "de", false); }, "ok");
  Check(ReadFileText(share + L"\\new.txt") == "abcde", "written content");
  Expect("write truncates", [&] { write(L"new.txt", 0, "x", true); }, "ok");
  Check(ReadFileText(share + L"\\new.txt") == "x", "truncated content");
  Expect("write missing without truncate", [&] { write(L"none.txt", 0, "x", false); }, "drive_not_found");
  Expect("write to a folder", [&] { write(L"sub", 0, "x", true); }, "drive_is_directory");
  Expect("write in a missing folder", [&] { write(L"nofolder/x.txt", 0, "x", true); }, "drive_not_found");
  Expect("truncating write at an offset", [&] { write(L"new.txt", 1, "x", true); }, "drive_invalid_path");

  // create
  Expect("create folder", [&] { files.Create("s1", L"dir1", true, false); }, "ok");
  Expect("create folder again", [&] { files.Create("s1", L"dir1", true, false); }, "drive_exists");
  Expect("create file", [&] { files.Create("s1", L"dir1/f.txt", false, false); }, "ok");
  Expect("create file again", [&] { files.Create("s1", L"dir1/f.txt", false, false); }, "drive_exists");
  Check(WriteFileText(share + L"\\dir1\\f.txt", "data"), "fixture f.txt content");
  Expect("create file truncating", [&] { files.Create("s1", L"dir1/f.txt", false, true); }, "ok");
  Check(ReadFileText(share + L"\\dir1\\f.txt").empty(), "create truncate empties");
  Expect("create in missing folder", [&] { files.Create("s1", L"missing/x", true, false); }, "drive_not_found");
  Expect("create the root", [&] { files.Create("s1", L"", true, false); }, "drive_exists");
  const std::wstring longName(200, L'n');
  Expect("create a long name", [&] { files.Create("s1", longName, false, false); }, "ok");

  // Mark-of-the-Web on what the remote desktop creates or writes (the fixture
  // folder is on the temporary folder's volume; skipped where it has no
  // named streams).
  {
    DWORD flags = 0;
    GetVolumeInformationW((share.substr(0, 3)).c_str(), nullptr, 0, nullptr, nullptr, &flags, nullptr, 0);
    if (flags & FILE_NAMED_STREAMS) {
      const std::string internet = "[ZoneTransfer]\r\nZoneId=3\r\nReferrerUrl=about:internet\r\nHostUrl=about:internet\r\n";
      const auto zone = [&](const std::wstring& name) { return ReadFileText(L"\\\\?\\" + share + L"\\" + name + L":Zone.Identifier"); };
      Check(zone(L"dir1\\f.txt") == internet, "a created file is marked Internet zone");
      Check(zone(longName) == internet, "a created empty file is marked");
      Check(zone(L"new.txt") == internet, "a written file is marked");
      Check(zone(L"dir1") == "<missing>", "a created folder carries no mark");
      Check(zone(L"a.txt") == "<missing>", "a file the remote only read stays unmarked");
      Check(WriteFileText(share + L"\\pc.txt", "pc"), "fixture pc.txt");
      Expect("append to a PC file", [&] { write(L"pc.txt", 2, "!", false); }, "ok");
      Check(zone(L"pc.txt") == internet, "a PC file the remote wrote into is marked");
      Check(WriteFileText(share + L"\\pc.txt:Zone.Identifier", "[ZoneTransfer]\r\nZoneId=0\r\n"), "fixture local-zone mark");
      Expect("overwrite a locally marked file", [&] { write(L"pc.txt", 0, "y", true); }, "ok");
      Check(zone(L"pc.txt") == internet, "a weaker zone is replaced by the Internet zone");
      const std::string restricted = "[ZoneTransfer]\r\nZoneId=4\r\n";
      Check(WriteFileText(share + L"\\pc.txt:Zone.Identifier", restricted), "fixture restricted-zone mark");
      Expect("write a restricted-zone file", [&] { write(L"pc.txt", 0, "z", true); }, "ok");
      Check(zone(L"pc.txt") == restricted, "a Restricted zone mark is kept");
      Check(ReadFileText(share + L"\\pc.txt") == "z", "the marked file holds the written content");
      Expect("remove pc.txt", [&] { files.Delete("s1", L"pc.txt"); }, "ok");
    } else {
      std::printf("note: skipped the Mark-of-the-Web checks (the temporary folder's volume has no named streams)\n");
    }
  }

  // Shell metadata names are never made by the remote desktop.
  for (const auto* name : {L"desktop.ini", L"Desktop.INI", L"autorun.inf", L"AUTORUN.INF", L"x.lnk", L"x.LNK", L".lnk", L"x.url",
                           L"x.scf", L"Documents.library-ms", L"Search.searchConnector-ms", L"x.SEARCHCONNECTOR-MS"}) {
    Check(multitap::drive::ShellMetadataName(name), "shell metadata name recognised");
    Check(Code([&] { files.Create("s1", name, false, false); }) == "drive_denied", "creating a shell metadata file is refused");
    Check(Code([&] { files.Create("s1", std::wstring(L"sub/") + name, true, false); }) == "drive_denied", "creating a shell metadata folder is refused");
    Check(Code([&] { files.Write("s1", name, 0, reinterpret_cast<const uint8_t*>("x"), 1, true); }) == "drive_denied", "writing a shell metadata file is refused");
    Check(Code([&] { files.Rename("s1", L"a.txt", name, false); }) == "drive_denied", "renaming to a shell metadata name is refused");
    Check(GetFileAttributesW((share + L"\\" + name).c_str()) == INVALID_FILE_ATTRIBUTES, "no shell metadata file was made");
  }
  for (const auto* name : {L"desktop.ini.txt", L"my desktop.ini", L"lnk", L".lnk.txt", L"x.lnkx", L"autorun.inf.bak", L"url", L"a.txt"}) {
    Check(!multitap::drive::ShellMetadataName(name), "an ordinary name is not shell metadata");
  }
  Check(WriteFileText(share + L"\\desktop.ini", "[.ShellClassInfo]"), "fixture PC desktop.ini");
  Expect("an existing PC desktop.ini is not overwritten", [&] { write(L"desktop.ini", 0, "x", true); }, "drive_denied");
  Check(ReadFileText(share + L"\\desktop.ini") == "[.ShellClassInfo]", "the PC desktop.ini is unchanged");
  Expect("an existing PC desktop.ini is still readable", [&] { files.Read("s1", L"desktop.ini", 0, 10); }, "ok");
  Expect("an existing PC desktop.ini may be deleted", [&] { files.Delete("s1", L"desktop.ini"); }, "ok");

  // rename
  Expect("rename file", [&] { files.Rename("s1", L"dir1/f.txt", L"dir1/g.txt", false); }, "ok");
  Check(GetFileAttributesW((share + L"\\dir1\\g.txt").c_str()) != INVALID_FILE_ATTRIBUTES, "renamed file exists");
  Expect("rename onto existing", [&] { files.Rename("s1", L"new.txt", L"dir1/g.txt", false); }, "drive_exists");
  Expect("rename replacing", [&] { files.Rename("s1", L"new.txt", L"dir1/g.txt", true); }, "ok");
  Check(ReadFileText(share + L"\\dir1\\g.txt") == "x", "replaced content");
  Expect("rename missing", [&] { files.Rename("s1", L"gone.txt", L"x.txt", false); }, "drive_not_found");
  Expect("rename into missing folder", [&] { files.Rename("s1", L"a.txt", L"nofolder/a.txt", false); }, "drive_not_found");
  Expect("rename folder", [&] { files.Rename("s1", L"dir1", L"dir2", false); }, "ok");
  // Case-only rename (Explorer sends no Overwrite): the destination "exists"
  // as the same object, which is allowed; a different existing file is not.
  Check(WriteFileText(share + L"\\Report.txt", "case"), "fixture Report.txt");
  Expect("case-only rename of a file", [&] { files.Rename("s1", L"Report.txt", L"report.txt", false); }, "ok");
  {
    WIN32_FIND_DATAW found{};
    HANDLE find = FindFirstFileW((share + L"\\report.txt").c_str(), &found);
    Check(find != INVALID_HANDLE_VALUE && std::wstring(found.cFileName) == L"report.txt", "case-only rename changed the stored capitalisation");
    if (find != INVALID_HANDLE_VALUE) FindClose(find);
  }
  Check(ReadFileText(share + L"\\report.txt") == "case", "case-only rename kept the content");
  Expect("case-only rename of a folder", [&] { files.Rename("s1", L"dir2", L"DIR2", false); }, "ok");
  Expect("case-only rename back", [&] { files.Rename("s1", L"DIR2", L"dir2", false); }, "ok");
  Check(WriteFileText(share + L"\\other.txt", "o"), "fixture other.txt");
  Expect("different file onto existing stays refused", [&] { files.Rename("s1", L"other.txt", L"REPORT.txt", false); }, "drive_exists");
  Check(ReadFileText(share + L"\\report.txt") == "case", "refused rename left the target alone");
  Expect("remove report.txt", [&] { files.Delete("s1", L"report.txt"); }, "ok");
  Expect("remove other.txt", [&] { files.Delete("s1", L"other.txt"); }, "ok");

  // deletable: what a deletion would answer now, and nothing is deleted. A program here that has the file open and shares it
  // for reading only (as Word does), one that runs it, and one that only reads it with everything shared.
  {
    const std::wstring held = share + L"\\dir2\\g.txt", image = share + L"\\run.exe"; wchar_t self[MAX_PATH]{};
    Expect("deletable: a folder with something in it", [&] { files.Deletable("s1", L"dir2"); }, "drive_not_empty");
    Expect("deletable: a file", [&] { files.Deletable("s1", L"dir2/g.txt"); }, "ok");
    HANDLE open = CreateFileW(held.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Check(open != INVALID_HANDLE_VALUE, "fixture: a program has g.txt open");
    Expect("deletable: a file a program has open", [&] { files.Deletable("s1", L"dir2/g.txt"); }, "drive_busy");
    Expect("delete: a file a program has open", [&] { files.Delete("s1", L"dir2/g.txt"); }, "drive_busy");
    CloseHandle(open);
    open = CreateFileW(held.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Expect("deletable: a file open with everything shared", [&] { files.Deletable("s1", L"dir2/g.txt"); }, "ok");
    CloseHandle(open);
    GetModuleFileNameW(nullptr, self, MAX_PATH); Check(CopyFileW(self, image.c_str(), FALSE) != FALSE, "fixture run.exe");
    open = CreateFileW(image.c_str(), GENERIC_READ | GENERIC_EXECUTE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    HANDLE section = CreateFileMappingW(open, nullptr, PAGE_READONLY | SEC_IMAGE, 0, 0, nullptr); CloseHandle(open);
    void* view = section ? MapViewOfFile(section, FILE_MAP_READ, 0, 0, 0) : nullptr; Check(view != nullptr, "fixture: run.exe is mapped as a running program is");
    Expect("deletable: a program that runs", [&] { files.Deletable("s1", L"run.exe"); }, "drive_denied");
    Expect("delete: a program that runs", [&] { files.Delete("s1", L"run.exe"); }, "drive_denied");
    Expect("stat to write: a program that runs", [&] { files.Stat("s1", L"run.exe", true); }, "drive_busy");
    if (view) UnmapViewOfFile(view);
    if (section) CloseHandle(section);
    Expect("deletable: the program ended", [&] { files.Deletable("s1", L"run.exe"); }, "ok");
    Expect("delete run.exe", [&] { files.Delete("s1", L"run.exe"); }, "ok");
    CreateDirectoryW((share + L"\\empty").c_str(), nullptr);
    Expect("deletable: an empty folder", [&] { files.Deletable("s1", L"empty"); }, "ok");
    Expect("deletable: missing", [&] { files.Deletable("s1", L"gone.txt"); }, "drive_not_found");
    Expect("deletable: the root", [&] { files.Deletable("s1", L""); }, "drive_denied");
    if (junction) Expect("deletable: through a link", [&] { files.Deletable("s1", L"link/secret.txt"); }, "drive_link_refused");
    Check(ReadFileText(held) == "x" && GetFileAttributesW((share + L"\\empty").c_str()) != INVALID_FILE_ATTRIBUTES, "asking deleted nothing");
    Expect("delete the empty folder", [&] { files.Delete("s1", L"empty"); }, "ok");
  }

  // stat that asks to write: what a write would answer now, and nothing of the file changes. A program here that has the file open
  // and lets others only read it (as Office does) or not even that, one that shares everything, and this app's own reads and writes.
  {
    const std::wstring plan = share + L"\\plan.xlsx"; constexpr DWORD all = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    const auto open = [&](DWORD access, DWORD shared) { return CreateFileW(plan.c_str(), access, shared, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr); };
    const auto state = [&] { WIN32_FILE_ATTRIBUTE_DATA data{}; GetFileAttributesExW(plan.c_str(), GetFileExInfoStandard, &data); return data; };
    Check(WriteFileText(plan, "plan"), "fixture plan.xlsx");
    const auto before = state(); const Entry plain = files.Stat("s1", L"plan.xlsx"); Entry told;
    Expect("stat to write: a free file", [&] { told = files.Stat("s1", L"plan.xlsx", true); }, "ok");
    Check(told.name == L"plan.xlsx" && !told.dir && !told.readOnly && told.size == 4 && told.modified == plain.modified && told.modifiedTicks == plain.modifiedTicks && told.created == plain.created &&
          told.createdTicks == plain.createdTicks && told.attributes == plain.attributes, "it is answered as without write");
    struct { const char* what; DWORD access, shared; const char* code; } const cases[]{
        {"stat to write: open here to write, others may read", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, "drive_busy"},
        {"stat to write: open here to read, others may read", GENERIC_READ, FILE_SHARE_READ, "drive_busy"},
        {"stat to write: open here for one program alone", GENERIC_READ, 0, "drive_busy"},
        {"stat to write: open here with everything shared", GENERIC_READ | GENERIC_WRITE, all, "ok"},
        {"stat to write: while this app writes it", GENERIC_WRITE | FILE_READ_ATTRIBUTES, all, "ok"},
        {"stat to write: while this app reads it", GENERIC_READ, all, "ok"}};
    for (const auto& one : cases) {
      HANDLE held = open(one.access, one.shared);
      Check(held != INVALID_HANDLE_VALUE, "fixture: a program has plan.xlsx open");
      Expect(one.what, [&] { (void)files.Stat("s1", L"plan.xlsx", true); }, one.code);
      if (std::string(one.code) != "ok") Expect("a write says the same", [&] { write(L"plan.xlsx", 0, "x", false); }, one.code);
      Expect("a plain stat never asks that", [&] { (void)files.Stat("s1", L"plan.xlsx"); }, "ok");
      CloseHandle(held);
    }
    const auto after = state();
    Check(ReadFileText(plan) == "plan" && ReadFileText(plan + L":Zone.Identifier") == "<missing>" && before.dwFileAttributes == after.dwFileAttributes && CompareFileTime(&before.ftLastWriteTime, &after.ftLastWriteTime) == 0 &&
          CompareFileTime(&before.ftCreationTime, &after.ftCreationTime) == 0, "asking changed nothing of the file and marked nothing");
    HANDLE alone = open(GENERIC_READ | GENERIC_WRITE | DELETE, 0);
    Check(alone != INVALID_HANDLE_VALUE, "no handle is kept for it");
    // An online-only file is not opened for the question (Windows could fetch it), so nobody is told here who has it open.
    CloseHandle(alone); SetFileAttributesW(plan.c_str(), FILE_ATTRIBUTE_ARCHIVE | FILE_ATTRIBUTE_OFFLINE); alone = open(GENERIC_READ, 0);
    Expect("stat to write: an online-only file is not asked", [&] { told = files.Stat("s1", L"plan.xlsx", true); }, "ok");
    Check(told.attributes == (FILE_ATTRIBUTE_ARCHIVE | FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS), "it says that it is online-only");
    CloseHandle(alone); SetFileAttributesW(plan.c_str(), FILE_ATTRIBUTE_READONLY);
    Expect("stat to write: a read-only file", [&] { (void)files.Stat("s1", L"plan.xlsx", true); }, "drive_denied");
    SetFileAttributesW(plan.c_str(), FILE_ATTRIBUTE_NORMAL);
    Expect("stat to write: a folder is answered as ever", [&] { told = files.Stat("s1", L"dir2", true); }, "ok");
    Check(told.dir && told.name == L"dir2", "the folder's entry");
    Expect("stat to write: missing", [&] { (void)files.Stat("s1", L"gone.xlsx", true); }, "drive_not_found");
    for (const auto* name : {L"desktop.ini", L"x.lnk"}) {
      Check(WriteFileText(share + L"\\" + name, "x"), "fixture: a name the desktop never writes");
      Expect("stat to write: a name the desktop never writes", [&] { (void)files.Stat("s1", name, true); }, "drive_denied");
      Expect("and it may be looked at", [&] { (void)files.Stat("s1", name); }, "ok");
      DeleteFileW((share + L"\\" + name).c_str());
    }
    if (junction) Expect("stat to write: through a link", [&] { (void)files.Stat("s1", L"link/secret.txt", true); }, "drive_link_refused");
    Expect("remove plan.xlsx", [&] { files.Delete("s1", L"plan.xlsx"); }, "ok");
  }

  // delete
  Expect("delete non-empty folder", [&] { files.Delete("s1", L"dir2"); }, "drive_not_empty");
  Expect("delete file", [&] { files.Delete("s1", L"dir2/g.txt"); }, "ok");
  Expect("delete empty folder", [&] { files.Delete("s1", L"dir2"); }, "ok");
  Check(GetFileAttributesW((share + L"\\dir2").c_str()) == INVALID_FILE_ATTRIBUTES, "folder deleted");
  Expect("delete missing", [&] { files.Delete("s1", L"dir2"); }, "drive_not_found");
  Expect("delete the root", [&] { files.Delete("s1", L""); }, "drive_denied");

  // touch: times to 100 ns and marks, any of them alone, and the answer is what the file has then
  {
    constexpr uint64_t epoch = 116444736000000000ULL;
    const auto on = [&](const wchar_t* name) { return share + L"\\" + name; };
    const auto marks = [&](const wchar_t* name) { return GetFileAttributesW(on(name).c_str()); };
    const auto time = [&](const wchar_t* name, bool created) {
      WIN32_FILE_ATTRIBUTE_DATA data{};
      GetFileAttributesExW(on(name).c_str(), GetFileExInfoStandard, &data);
      const FILETIME& at = created ? data.ftCreationTime : data.ftLastWriteTime;
      return ((uint64_t(at.dwHighDateTime) << 32) | at.dwLowDateTime) - epoch;
    };
    const auto entryOf = [&](const wchar_t* name) {
      for (const auto& entry : files.List("s1", L"")) if (entry.name == name) return entry;
      return Entry{};
    };
    Expect("touch", [&] { a = files.Touch("s1", L"a.txt", Change{1700000000123LL, 1690000000001LL, 4567, 9999, {}}); }, "ok");
    Check(time(L"a.txt", false) == 17000000001234567ULL && time(L"a.txt", true) == 16900000000019999ULL, "touch sets both times to 100 ns");
    for (const Entry& seen : {a, files.Stat("s1", L"a.txt"), entryOf(L"a.txt")}) {
      Check(seen.name == L"a.txt" && seen.size == 5 && seen.modified == 1700000000123LL && seen.modifiedTicks == 4567 && seen.created == 1690000000001LL && seen.createdTicks == 9999,
            "the answer, stat and list tell the times to 100 ns");
    }
    Expect("touch the modified time alone", [&] { files.Touch("s1", L"a.txt", Change{1700000000000LL}); }, "ok");
    Check(time(L"a.txt", false) == 17000000000000000ULL && time(L"a.txt", true) == 16900000000019999ULL, "the creation time stays");
    Expect("touch the creation time alone", [&] { files.Touch("s1", L"a.txt", Change{{}, 1600000000000LL, 0, 1, {}}); }, "ok");
    Check(time(L"a.txt", false) == 17000000000000000ULL && time(L"a.txt", true) == 16000000000000001ULL, "the modified time stays");

    // Marks: the four that cross, and no other is lost.
    Check(SetFileAttributesW(on(L"a.txt").c_str(), FILE_ATTRIBUTE_ARCHIVE | FILE_ATTRIBUTE_NOT_CONTENT_INDEXED) != FALSE, "fixture not indexed");
    for (const uint32_t wanted : {0x21u, 0x22u, 0x24u, 0x27u, 0x02u, 0x00u, 0x20u}) {
      Expect("touch marks", [&] { a = files.Touch("s1", L"a.txt", Change{{}, {}, 0, 0, wanted}); }, "ok");
      Check((marks(L"a.txt") & 0x27) == wanted && (marks(L"a.txt") & FILE_ATTRIBUTE_NOT_CONTENT_INDEXED), "the file has the marks it was given, and those that do not cross");
      Check(a.attributes == wanted && a.readOnly == ((wanted & 1) != 0) && entryOf(L"a.txt").attributes == wanted && files.Stat("s1", L"a.txt").attributes == wanted, "the answer, list and stat tell the marks");
    }
    Check(time(L"a.txt", false) == 17000000000000000ULL && time(L"a.txt", true) == 16000000000000001ULL, "marks leave the times alone");
    // A read-only file takes no writes and is not deleted until its mark is cleared.
    Check(WriteFileText(on(L"locked.txt"), "l"), "fixture locked.txt");
    Expect("make a file read-only", [&] { files.Touch("s1", L"locked.txt", Change{{}, {}, 0, 0, 0x21u}); }, "ok");
    Expect("write to a read-only file", [&] { write(L"locked.txt", 0, "x", false); }, "drive_denied");
    Expect("delete a read-only file", [&] { files.Delete("s1", L"locked.txt"); }, "drive_denied");
    Expect("clear the read-only mark", [&] { files.Touch("s1", L"locked.txt", Change{{}, {}, 0, 0, 0u}); }, "ok");
    Check(marks(L"locked.txt") == FILE_ATTRIBUTE_NORMAL, "no mark is left");
    Expect("write again", [&] { write(L"locked.txt", 0, "x", false); }, "ok");
    Expect("delete it", [&] { files.Delete("s1", L"locked.txt"); }, "ok");

    // Made with marks: the zone mark is there all the same, and what is written later finds the file open to it.
    DWORD streams = 0;
    GetVolumeInformationW(share.substr(0, 3).c_str(), nullptr, 0, nullptr, nullptr, &streams, nullptr, 0);
    const auto zoned = [&](const wchar_t* name) { return !(streams & FILE_NAMED_STREAMS) || ReadFileText(L"\\\\?\\" + on(name) + L":Zone.Identifier").find("ZoneId=3") != std::string::npos; };
    Expect("create a hidden file", [&] { files.Create("s1", L"~$a.docx", false, false, 0x22u); }, "ok");
    Expect("write into the hidden file", [&] { write(L"~$a.docx", 0, "me", false); }, "ok");
    Check((marks(L"~$a.docx") & 0x27) == 0x22 && zoned(L"~$a.docx") && ReadFileText(on(L"~$a.docx")) == "me", "a hidden file is hidden, marked and written");
    Expect("create a hidden system file", [&] { files.Create("s1", L"hs.dat", false, false, 0x26u); }, "ok");
    Expect("write into the hidden system file", [&] { write(L"hs.dat", 0, "hs", true); }, "ok");
    Check((marks(L"hs.dat") & 0x27) == 0x26 && zoned(L"hs.dat"), "a hidden system file keeps its marks when it is written");
    Expect("create a read-only file", [&] { files.Create("s1", L"ro.dat", false, false, 0x21u); }, "ok");
    Check((marks(L"ro.dat") & 0x27) == 0x21 && zoned(L"ro.dat"), "a read-only file is made with its zone mark");
    Expect("create an ordinary file", [&] { files.Create("s1", L"plain.dat", false, false); }, "ok");
    Check((marks(L"plain.dat") & 0x27) == 0x20, "an ordinary file has ARCHIVE");
    for (const auto* name : {L"~$a.docx", L"hs.dat", L"ro.dat", L"plain.dat"}) Check(SetFileAttributesW(on(name).c_str(), FILE_ATTRIBUTE_NORMAL) && DeleteFileW(on(name).c_str()), "remove a fixture");

    // A file whose contents are only online shows both marks of that, whichever Windows says it with, and keeps them. Only a sync
    // program makes one; OFFLINE any program may set, and nothing here is read for it.
    constexpr uint32_t online = FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS, archive = FILE_ATTRIBUTE_ARCHIVE;
    for (const DWORD said : {FILE_ATTRIBUTE_OFFLINE, FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS, FILE_ATTRIBUTE_RECALL_ON_OPEN, 0x501600}) {
      Check(multitap::drive::MarksOf(said | archive) == (online | archive) && multitap::drive::MarksOf(said | FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN) == FILE_ATTRIBUTE_HIDDEN, "an online-only file shows both marks, a folder none");
    }
    Check(multitap::drive::MarksOf(archive | FILE_ATTRIBUTE_SPARSE_FILE | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_PINNED | FILE_ATTRIBUTE_COMPRESSED) == archive, "a file that is here shows neither");
    Check(WriteFileText(on(L"online.jpg"), "jpeg") && SetFileAttributesW(on(L"online.jpg").c_str(), archive | FILE_ATTRIBUTE_OFFLINE), "fixture online.jpg");
    Check(entryOf(L"online.jpg").attributes == (online | archive) && files.Stat("s1", L"online.jpg").attributes == (online | archive), "list and stat tell that a file is online-only");
    Expect("hide an online-only file", [&] { a = files.Touch("s1", L"online.jpg", Change{{}, {}, 0, 0, 0x22u}); }, "ok");
    Check(a.attributes == (online | 0x22u) && marks(L"online.jpg") == (0x22u | FILE_ATTRIBUTE_OFFLINE), "it stays online-only");
    Check(DeleteFileW(on(L"online.jpg").c_str()) != FALSE, "remove online.jpg");

    // A folder is hidden or not; SYSTEM and READONLY, which make Explorer follow its desktop.ini, are never given. Its times are its own.
    Expect("create a hidden folder", [&] { files.Create("s1", L"hidden", true, false, 0x02u); }, "ok");
    Check(marks(L"hidden") == (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN), "the folder is hidden");
    Expect("show the folder", [&] { a = files.Touch("s1", L"hidden", Change{{}, {}, 0, 0, 0u}); }, "ok");
    Check(marks(L"hidden") == FILE_ATTRIBUTE_DIRECTORY && a.dir && a.name == L"hidden" && a.attributes == 0, "the folder shows again");
    Expect("give a folder every mark", [&] { files.Touch("s1", L"hidden", Change{{}, {}, 0, 0, 0x27u}); }, "ok");
    Check(marks(L"hidden") == (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN), "a folder takes HIDDEN only");
    Check(SetFileAttributesW(on(L"hidden").c_str(), FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM) != FALSE, "fixture system folder");
    Check(entryOf(L"hidden").attributes == 0x06 && files.Stat("s1", L"hidden").attributes == 0x06, "a folder shows HIDDEN and SYSTEM");
    Expect("show the system folder", [&] { a = files.Touch("s1", L"hidden", Change{{}, {}, 0, 0, 0u}); }, "ok");
    Check(marks(L"hidden") == (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_SYSTEM) && a.attributes == 0x04, "its SYSTEM mark is not the desktop's to clear");
    Check(RemoveDirectoryW(on(L"hidden").c_str()) != FALSE, "remove the folder");
    Expect("touch a folder's time", [&] { files.Touch("s1", L"sub", Change{0}); }, "drive_is_directory");
    Expect("touch the root", [&] { files.Touch("s1", L"", Change{{}, {}, 0, 0, 0x02u}); }, "drive_is_directory");
    Expect("touch missing", [&] { files.Touch("s1", L"gone.txt", Change{0}); }, "drive_not_found");

    // Marks open no way to the names Explorer reads as instructions.
    Expect("a desktop.ini with its usual marks", [&] { files.Create("s1", L"desktop.ini", false, false, 0x26u); }, "drive_denied");
    Check(marks(L"desktop.ini") == INVALID_FILE_ATTRIBUTES && WriteFileText(on(L"desktop.ini"), "x") && SetFileAttributesW(on(L"desktop.ini").c_str(), FILE_ATTRIBUTE_HIDDEN), "fixture PC desktop.ini");
    Expect("marks of a PC desktop.ini", [&] { files.Touch("s1", L"desktop.ini", Change{{}, {}, 0, 0, 0x26u}); }, "drive_denied");
    Check(marks(L"desktop.ini") == FILE_ATTRIBUTE_HIDDEN, "its marks are as they were");
    Expect("the time of a PC desktop.ini", [&] { files.Touch("s1", L"desktop.ini", Change{0}); }, "ok");
    Check(SetFileAttributesW(on(L"desktop.ini").c_str(), FILE_ATTRIBUTE_NORMAL) && DeleteFileW(on(L"desktop.ini").c_str()), "remove the PC desktop.ini");
  }

  // setsize / flush (the "fs" revision) and write beyond the end
  {
    const auto sizeOf = [&](const wchar_t* path) { return files.Stat("s1", path).size; };
    Expect("setsize fixture", [&] { files.Create("s1", L"sz.bin", false, true); write(L"sz.bin", 0, "0123456789", true); }, "ok");
    Expect("setsize shrink", [&] { files.SetSize("s1", L"sz.bin", 4); }, "ok");
    Check(ReadFileText(share + L"\\sz.bin") == "0123", "setsize shrink truncates");
    Expect("setsize grow", [&] { files.SetSize("s1", L"sz.bin", 8); }, "ok");
    Check(ReadFileText(share + L"\\sz.bin") == std::string("0123\0\0\0\0", 8), "setsize grow zero-fills");
    Expect("setsize same size", [&] { files.SetSize("s1", L"sz.bin", 8); }, "ok");
    Expect("setsize to zero", [&] { files.SetSize("s1", L"sz.bin", 0); }, "ok");
    Check(sizeOf(L"sz.bin") == 0, "setsize to zero empties");
    Expect("write beyond the end extends", [&] { write(L"sz.bin", 6, "ab", false); }, "ok");
    Check(ReadFileText(share + L"\\sz.bin") == std::string("\0\0\0\0\0\0ab", 8), "gap before a write beyond the end reads as zeros");
    // Above 4 GiB: only where the volume keeps the file sparse (else skipped).
    constexpr uint64_t big = 5ULL * 1024 * 1024 * 1024;
    HANDLE sparseFile = CreateFileW((share + L"\\sz.bin").c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD sparseBytes = 0;
    const bool sparse = sparseFile != INVALID_HANDLE_VALUE && DeviceIoControl(sparseFile, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &sparseBytes, nullptr);
    if (sparseFile != INVALID_HANDLE_VALUE) CloseHandle(sparseFile);
    const auto grown = sparse ? Code([&] { files.SetSize("s1", L"sz.bin", big); }) : "sparse_not_supported";
    if (grown == "ok") {
      Check(sizeOf(L"sz.bin") == big, "size above 4 GiB is reported in 64 bits");
      Expect("write above 4 GiB", [&] { write(L"sz.bin", big + 3, "z", false); }, "ok");
      Check(sizeOf(L"sz.bin") == big + 4, "write above 4 GiB extends to offset + 1");
      Expect("read above 4 GiB", [&] { bytes = files.Read("s1", L"sz.bin", big + 3, 10); }, "ok");
      Check(std::string(bytes.begin(), bytes.end()) == "z", "read above 4 GiB");
    } else {
      std::printf("note: skipped the above-4-GiB checks (setsize of 5 GiB answered %s: no room or no sparse files)\n", grown.c_str());
    }
    Expect("setsize back to small", [&] { files.SetSize("s1", L"sz.bin", 1); }, "ok");
    Expect("setsize above the protocol bound", [&] { files.SetSize("s1", L"sz.bin", 9007199254740992ULL); }, "drive_invalid_path");
    Expect("read above the protocol bound", [&] { files.Read("s1", L"sz.bin", UINT64_MAX, 1); }, "drive_invalid_path");
    Expect("write offset overflow", [&] { write(L"sz.bin", UINT64_MAX, "x", false); }, "drive_invalid_path");
    Expect("write end above the protocol bound", [&] { write(L"sz.bin", 9007199254740991ULL, "x", false); }, "drive_invalid_path");
    Check(sizeOf(L"sz.bin") == 1, "refused offsets do not extend or overwrite the file");
    Expect("setsize missing", [&] { files.SetSize("s1", L"none-sz.bin", 1); }, "drive_not_found");
    Expect("setsize missing folder", [&] { files.SetSize("s1", L"nofolder/x.bin", 1); }, "drive_not_found");
    Expect("setsize a folder", [&] { files.SetSize("s1", L"sub", 1); }, "drive_is_directory");
    Expect("setsize the root", [&] { files.SetSize("s1", L"", 1); }, "drive_is_directory");
    Expect("flush a file", [&] { files.Flush("s1", L"sz.bin"); }, "ok");
    // Successful writes do not imply that a later flush can open the file.
    // A new local lock or read-only attribute must never become a false ACK.
    const std::wstring flushPath = share + L"\\sz.bin";
    HANDLE flushLock = CreateFileW(flushPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Check(flushLock != INVALID_HANDLE_VALUE, "create flush sharing-denial fixture");
    if (flushLock != INVALID_HANDLE_VALUE) {
      Expect("flush reports a new local sharing lock", [&] { files.Flush("s1", L"sz.bin"); }, "drive_busy");
      CloseHandle(flushLock);
    }
    const DWORD flushAttributes = GetFileAttributesW(flushPath.c_str());
    Check(flushAttributes != INVALID_FILE_ATTRIBUTES && SetFileAttributesW(flushPath.c_str(), flushAttributes | FILE_ATTRIBUTE_READONLY), "create flush access-denial fixture");
    Expect("flush reports a new local write denial", [&] { files.Flush("s1", L"sz.bin"); }, "drive_denied");
    Check(SetFileAttributesW(flushPath.c_str(), flushAttributes) != FALSE, "restore private flush fixture attributes");
    Expect("flush succeeds after the local denial ends", [&] { files.Flush("s1", L"sz.bin"); }, "ok");
    Expect("flush a folder", [&] { files.Flush("s1", L"sub"); }, "ok");
    Expect("flush the root", [&] { files.Flush("s1", L""); }, "ok");
    Expect("flush missing", [&] { files.Flush("s1", L"none-sz.bin"); }, "drive_not_found");
    Expect("flush a bad path", [&] { files.Flush("s1", L"../x"); }, "drive_invalid_path");
    Expect("flush an unknown share", [&] { files.Flush("nope", L"a.txt"); }, "drive_share_unknown");
    Expect("setsize an unknown share", [&] { files.SetSize("nope", L"a.txt", 1); }, "drive_share_unknown");
    if (junction) {
      Expect("setsize through junction", [&] { files.SetSize("s1", L"link/secret.txt", 0); }, "drive_link_refused");
      Expect("flush through junction", [&] { files.Flush("s1", L"link/secret.txt"); }, "drive_link_refused");
      Check(ReadFileText(outside + L"\\secret.txt") == "secret", "setsize through a junction left the outside file alone");
    }
    if (symlink) {
      Expect("setsize symlink", [&] { files.SetSize("s1", L"slink.txt", 0); }, "drive_link_refused");
      Expect("flush symlink", [&] { files.Flush("s1", L"slink.txt"); }, "drive_link_refused");
      Check(ReadFileText(outside + L"\\secret.txt") == "secret", "setsize through a symlink left the outside file alone");
    }
    Expect("setsize cleanup", [&] { files.Delete("s1", L"sz.bin"); }, "ok");
  }

  // Deterministic mutation between validation and rename, inside this fixture.
  {
    const auto parent = share + L"\\pinned-parent", moved = share + L"\\parent-moved";
    CreateDirectoryW(parent.c_str(), nullptr); Check(WriteFileText(share + L"\\pinned-source.txt", "pinned"), "fixture pinned source");
    bool parentBlocked = false, sourceBlocked = false;
    Files guarded([&] {
      parentBlocked = !MoveFileExW(parent.c_str(), moved.c_str(), 0);
      sourceBlocked = !MoveFileExW((share + L"\\pinned-source.txt").c_str(), (outside + L"\\stolen-source.txt").c_str(), 0);
    });
    Expect("open anchored rename share", [&] { guarded.Open("guard", share, false); }, "ok");
    Expect("rename keeps source and destination parent pinned", [&] { guarded.Rename("guard", L"pinned-source.txt", L"pinned-parent/moved.txt", false); }, "ok");
    Check(parentBlocked && sourceBlocked, "checked rename handles prevent source or parent replacement");
    Check(ReadFileText(parent + L"\\moved.txt") == "pinned", "the checked source stayed inside the selected share");
    guarded.Close("guard");
    // Changing a checked empty parent's reparse tag must never redirect the
    // handle-relative target into the outside fixture directory.
    const auto linkParent = share + L"\\reparse-parent";
    CreateDirectoryW(linkParent.c_str(), nullptr); Check(WriteFileText(share + L"\\reparse-source.txt", "rooted"), "fixture reparse source");
    bool changed = false;
    Files reparse([&] { changed = MakeJunction(linkParent, outside, true); });
    Expect("open reparse race share", [&] { reparse.Open("guard", share, false); }, "ok");
    const auto outcome = Code([&] { reparse.Rename("guard", L"reparse-source.txt", L"reparse-parent/escaped.txt", false); });
    std::printf("note: late parent junction change %s; rename result %s\n", changed ? "applied" : "blocked", outcome.c_str());
    if (changed) Check(ClearJunction(linkParent), "remove only the fixture junction tag after the race");
    Check(GetFileAttributesW((outside + L"\\escaped.txt").c_str()) == INVALID_FILE_ATTRIBUTES, "a late parent reparse change cannot escape the share");
    Check(ReadFileText(outside + L"\\secret.txt") == "secret", "the outside fixture is unchanged");
    if (outcome == "ok") Check(ReadFileText(linkParent + L"\\escaped.txt") == "rooted", "relative rename used the original directory object");
    else Check(ReadFileText(share + L"\\reparse-source.txt") == "rooted", "refused reparse race preserves the original file");
    reparse.Close("guard");
  }

  // A write or a creation holds its parent folder (no delete sharing) until it
  // is done. A program on the PC may still rename another file in that folder
  // (a download finishing, a save through a temporary file: Windows opens the
  // target folder to add a file), and the folder itself still cannot be moved.
  {
    const auto folder = share + L"\\busy", moved = share + L"\\busy-moved";
    Check(CreateDirectoryW(folder.c_str(), nullptr) && WriteFileText(folder + L"\\download.tmp", "d") && WriteFileText(folder + L"\\save.tmp", "s"), "fixture busy folder");
    int renamed = 0, moves = 0;
    DWORD refused = 0;
    Files pinned({}, {}, [&] {
      const auto from = folder + (renamed ? L"\\save.tmp" : L"\\download.tmp"), to = folder + (renamed ? L"\\save.docx" : L"\\download.zip");
      if (MoveFileExW(from.c_str(), to.c_str(), 0)) ++renamed; else refused = GetLastError();
      if (MoveFileExW(folder.c_str(), moved.c_str(), 0)) ++moves;
    });
    Expect("open busy share", [&] { pinned.Open("busy", share, false); }, "ok");
    const uint8_t chunk[4] = {1, 2, 3, 4};
    Expect("write while a program renames another file of the folder", [&] { pinned.Write("busy", L"busy/copy.bin", 0, chunk, sizeof(chunk), true); }, "ok");
    Expect("create while a program renames another file of the folder", [&] { pinned.Create("busy", L"busy/newdir", true, false); }, "ok");
    if (refused) std::printf("  rename in the held folder refused: error %lu\n", refused);
    Check(renamed == 2, "a program on the PC renamed files in a folder a write or a creation held");
    Check(moves == 0, "the held folder itself could not be moved");
    pinned.Close("busy");
  }

  // The source and destination parent are already pinned, but no rename has
  // been issued yet. Ending the share now must retire this operation even if
  // a replacement channel immediately reopens the same id and directory.
  for (const bool reopen : {false, true}) {
    const auto folder = base + (reopen ? L"\\reopened" : L"\\retired");
    const auto source = folder + L"\\old.txt", target = folder + L"\\new.txt";
    Check(CreateDirectoryW(folder.c_str(), nullptr) && WriteFileText(source, "original"), "fixture pending rename");
    bool interrupted = false;
    Files* active = nullptr;
    Files pending([&] {
      if (interrupted) return;
      active->Close("pending");
      if (reopen) active->Open("pending", folder, false);
      interrupted = true;
    });
    active = &pending;
    Expect("open pending rename share", [&] { pending.Open("pending", folder, false); }, "ok");
    const auto rename = [&] { pending.Rename("pending", L"old.txt", L"new.txt", false); };
    Expect(reopen ? "a replacement root cannot authorize a retired rename" : "close retires a pending rename",
           rename, "drive_share_unknown");
    Check(interrupted && pending.Has("pending") == reopen, "the intended root change completed before rename");
    Check(ReadFileText(source) == "original" && GetFileAttributesW(target.c_str()) == INVALID_FILE_ATTRIBUTES,
          reopen ? "reopening the same id keeps the original file" : "closing the share keeps the original file");
    if (reopen) {
      Expect("a fresh rename uses the replacement root", rename, "ok");
      Check(ReadFileText(target) == "original", "the fresh rename kept the file contents");
      pending.Close("pending");
    }
  }

  // Exercise the same binding and disposal queue as the platform channel.
  // A worker may already have locked a ticket before the UI retires it.
  {
    multitap::drive::ShareBindings shares;
    const auto folder = base + L"\\bindings";
    Check(CreateDirectoryW(folder.c_str(), nullptr) != 0, "binding fixture");
    const auto path = folder + L"\\current.txt";
    Check(WriteFileText(path, "first"), "binding fixture bytes");
    const auto other = shares.BeginOpen("other", true);
    other.lock()->Open("other", outside, true);
    auto first = shares.BeginOpen("one", true).lock();
    first->Open("one", folder, false);
    const auto queued = shares.Bind("one");
    shares.Revoke("one");
    shares.Revoke("one");
    const auto second = shares.BeginOpen("one", true);
    second.lock()->Open("one", folder, false);
    shares.FailedOpen("one", queued);
    Check(shares.Bind("one").lock() == second.lock(), "late failed open leaves the new opening intact");
    Check(!shares.Current("one", queued) && shares.Current("one", second),
          "completed reads still belong to their original opening");
    const uint8_t data[] = {'o', 'k'};
    Expect("stale write on same directory", [&] {
      queued.lock()->Write("one", L"current.txt", 0, data, sizeof(data), true);
    }, "drive_share_unknown");
    Expect("late open on revoked instance", [&] { first->Open("one", folder, false); }, "drive_share_unknown");
    Check(ReadFileText(path) == "first", "retired write changed no bytes");
    Check(first->Retired() && shares.PendingRelease(), "revocation precedes physical release");
    first.reset();
    Check(!queued.expired(), "handle retained for worker cleanup");
    std::thread dispose([&] { shares.TakeRelease().reset(); });
    dispose.join();
    Check(queued.expired() && !shares.PendingRelease(), "worker releases old handle just once");
    Expect("new opening can write", [&] {
      second.lock()->Write("one", L"current.txt", 0, data, sizeof(data), true);
    }, "ok");
    Check(ReadFileText(path) == "ok", "fresh bytes visible");
    Check(shares.BeginOpen("one", false).expired() && shares.Bind("one").expired(),
          "a full queue refuses a new open and retires old access");
    Expect("busy reopen revokes previous write access", [&] { second.lock()->Delete("one", L"current.txt"); },
           "drive_share_unknown");
    Check(ReadFileText(path) == "ok" && other.lock()->Has("other"), "retirement does not affect other shares");
    const auto opening = shares.BeginOpen("one", true);
    shares.RevokeAll();
    Expect("an open queued before shutdown cannot start later", [&] { opening.lock()->Open("one", folder, false); },
           "drive_share_unknown");
    Check(other.lock()->Retired(), "shutdown revokes every opening");
    while (shares.PendingRelease()) shares.TakeRelease().reset();
    Check(other.expired() && second.expired() && opening.expired(), "no retained directories after shutdown");
  }

  // read-only share: reads only
  Expect("open read-only", [&] { files.Open("ro", share, true); }, "ok");
  Expect("read-only read", [&] { bytes = files.Read("ro", L"a.txt", 0, 5); }, "ok");
  Expect("read-only write", [&] { files.Write("ro", L"a.txt", 0, reinterpret_cast<const uint8_t*>("z"), 1, true); }, "drive_read_only");
  Expect("read-only create", [&] { files.Create("ro", L"x", true, false); }, "drive_read_only");
  Expect("read-only rename", [&] { files.Rename("ro", L"a.txt", L"b.txt", false); }, "drive_read_only");
  Expect("read-only delete", [&] { files.Delete("ro", L"a.txt"); }, "drive_read_only");
  Expect("read-only deletable", [&] { files.Deletable("ro", L"a.txt"); }, "drive_read_only");
  Expect("read-only stat to write", [&] { (void)files.Stat("ro", L"a.txt", true); }, "drive_read_only");
  Expect("read-only stat", [&] { (void)files.Stat("ro", L"a.txt"); }, "ok");
  Expect("read-only touch", [&] { files.Touch("ro", L"a.txt", Change{0}); }, "drive_read_only");
  Expect("read-only marks", [&] { files.Touch("ro", L"a.txt", Change{{}, {}, 0, 0, 0x22u}); }, "drive_read_only");
  Expect("read-only setsize", [&] { files.SetSize("ro", L"a.txt", 1); }, "drive_read_only");
  Expect("read-only flush is a no-op", [&] { files.Flush("ro", L"a.txt"); }, "ok");
  Check(ReadFileText(share + L"\\a.txt") == "hello", "read-only share left the file unchanged");

  // A share root that is itself a link is resolved once; paths stay inside its target.
  if (junction) {
    Expect("open a linked root", [&] { label = files.Open("lr", share + L"\\link", false); }, "ok");
    Expect("read inside the linked root", [&] { bytes = files.Read("lr", L"secret.txt", 0, 6); }, "ok");
    Check(std::string(bytes.begin(), bytes.end()) == "secret", "linked root content");
    Expect("linked root has no way back", [&] { files.Stat("lr", L".."); }, "drive_invalid_path");
  }

  Expect("close the linked root and the read-only share", [&] { files.Close("lr"); files.Close("ro"); }, "ok");
  files.Close("s1");
  Expect("closed share", [&] { files.Stat("s1", L""); }, "drive_share_unknown");

  // The share follows the folder, not the path.
  {
    const std::wstring follow = base + L"\\follow", renamed = base + L"\\renamed", parent = base + L"\\elsewhere";
    CreateDirectoryW(follow.c_str(), nullptr);
    Check(WriteFileText(follow + L"\\f.txt", "follow"), "fixture follow f.txt");
    Expect("open the followed folder", [&] { files.Open("fl", follow, false); }, "ok");
    Files::Status status;
    Expect("status", [&] { status = files.StatusOf("fl"); }, "ok");
    Check(!status.deleted && status.label == L"follow", "status before any change");
    Check(!status.offline, "a folder on a working disk is not offline");

    // Renamed on the PC while shared: operations keep working, the path follows.
    Check(MoveFileW(follow.c_str(), renamed.c_str()) != FALSE, "rename the shared folder on the PC");
    Expect("read after the root was renamed", [&] { bytes = files.Read("fl", L"f.txt", 0, 100); }, "ok");
    Check(std::string(bytes.begin(), bytes.end()) == "follow", "content after rename");
    Expect("write after rename", [&] { files.Write("fl", L"g.txt", 0, reinterpret_cast<const uint8_t*>("g"), 1, true); }, "ok");
    Check(ReadFileText(renamed + L"\\g.txt") == "g", "written into the renamed folder");
    Check(GetFileAttributesW((follow + L"\\g.txt").c_str()) == INVALID_FILE_ATTRIBUTES, "nothing written at the old path");
    Expect("status after rename", [&] { status = files.StatusOf("fl"); }, "ok");
    Check(!status.deleted && status.label == L"renamed", "label follows the rename");
    Check(status.path.size() >= 8 && status.path.compare(status.path.size() - 8, 8, L"\\renamed") == 0 && status.path.rfind(L"\\\\?\\", 0) != 0, "path follows the rename");

    // Moved under another folder.
    CreateDirectoryW(parent.c_str(), nullptr);
    Check(MoveFileW(renamed.c_str(), (parent + L"\\moved").c_str()) != FALSE, "move the shared folder on the PC");
    Expect("list after the root was moved", [&] { listed = files.List("fl", L""); }, "ok");
    Check(Listed(listed, L"f.txt") && Listed(listed, L"g.txt"), "listing after move");
    Expect("status after move", [&] { status = files.StatusOf("fl"); }, "ok");
    Check(status.label == L"moved", "label follows the move");

    // Deleted on the PC while shared: the share ends and stays ended.
    Check(DeleteFileW((parent + L"\\moved\\f.txt").c_str()) && DeleteFileW((parent + L"\\moved\\g.txt").c_str()), "empty the shared folder");
    Check(RemoveDirectoryW((parent + L"\\moved").c_str()) != FALSE, "delete the shared folder on the PC");
    Expect("status after delete", [&] { status = files.StatusOf("fl"); }, "ok");
    Check(status.deleted, "deleted root is reported");
    Expect("stat after delete", [&] { files.Stat("fl", L""); }, "drive_not_found");
    Expect("list after delete", [&] { files.List("fl", L""); }, "drive_not_found");
    // A folder of the same name made again is not the shared one.
    CreateDirectoryW((parent + L"\\moved").c_str(), nullptr);
    Check(WriteFileText(parent + L"\\moved\\f.txt", "new"), "fixture recreated f.txt") ;
    Expect("read after the folder was recreated", [&] { files.Read("fl", L"f.txt", 0, 10); }, "drive_not_found");
    Expect("write after the folder was recreated", [&] { files.Write("fl", L"h.txt", 0, reinterpret_cast<const uint8_t*>("h"), 1, true); }, "drive_not_found");
    Check(GetFileAttributesW((parent + L"\\moved\\h.txt").c_str()) == INVALID_FILE_ATTRIBUTES, "recreated folder untouched");
    files.Close("fl");
    Expect("closed followed share", [&] { files.Stat("fl", L""); }, "drive_share_unknown");
  }

  // Non-ASCII names (Korean, an emoji beyond the BMP), a path longer than
  // MAX_PATH, and the root of a drive as the share.
  {
    const std::wstring wide = base + L"\\wide";
    CreateDirectoryW(wide.c_str(), nullptr);
    Expect("open the unicode share", [&] { files.Open("u1", wide, false); }, "ok");
    const std::wstring korean = L"한글 보고서 \U0001F600.txt";
    const std::string text = "안녕";
    Expect("create a Korean name", [&] { files.Write("u1", korean, 0, reinterpret_cast<const uint8_t*>(text.data()), text.size(), true); }, "ok");
    Check(GetFileAttributesW((wide + L"\\" + korean).c_str()) != INVALID_FILE_ATTRIBUTES, "the Korean file exists on disk");
    std::vector<Entry> names;
    Expect("list Korean names", [&] { names = files.List("u1", L""); }, "ok");
    Check(Listed(names, korean), "a Korean and emoji name is listed intact");
    std::vector<uint8_t> back;
    Expect("read a Korean name", [&] { back = files.Read("u1", korean, 0, 100); }, "ok");
    Check(std::string(back.begin(), back.end()) == text, "content under a Korean name");
    Expect("rename to another Korean name", [&] { files.Rename("u1", korean, L"새 이름.txt", false); }, "ok");
    Expect("stat the new Korean name", [&] { files.Stat("u1", L"새 이름.txt"); }, "ok");
    // Six levels of 50 characters: far beyond MAX_PATH (260) inside the share.
    std::wstring relative, absolute = wide;
    for (int level = 0; level < 6; ++level) {
      const std::wstring part = std::wstring(48, L'a' + static_cast<wchar_t>(level)) + L"한글";
      relative += (relative.empty() ? L"" : L"/") + part;
      absolute += L"\\" + part;
      Expect("create a deep folder", [&] { files.Create("u1", relative, true, false); }, "ok");
    }
    Check(absolute.size() > 300, "the fixture path is longer than MAX_PATH");
    Expect("write below a long path", [&] { files.Write("u1", relative + L"/deep.txt", 0, reinterpret_cast<const uint8_t*>("d"), 1, true); }, "ok");
    Expect("stat below a long path", [&] { files.Stat("u1", relative + L"/deep.txt"); }, "ok");
    Expect("list a long path", [&] { names = files.List("u1", relative); }, "ok");
    Check(Listed(names, L"deep.txt"), "the file below a long path is listed");
    Expect("rename below a long path", [&] { files.Rename("u1", relative + L"/deep.txt", relative + L"/renamed.txt", false); }, "ok");
    Expect("rename back below a long path", [&] { files.Rename("u1", relative + L"/renamed.txt", relative + L"/deep.txt", false); }, "ok");
    // A share whose own root path is long (the folder the user picked).
    Expect("open a share at a long root", [&] { files.Open("u2", absolute, false); }, "ok");
    Expect("list a long root", [&] { names = files.List("u2", L""); }, "ok");
    Check(Listed(names, L"deep.txt"), "a share at a path longer than MAX_PATH works");
    files.Close("u2");
    files.Close("u1");
    // The root of a drive (the volume holding the temporary folder): label is
    // the letter, space is reported, nothing is written.
    const std::wstring driveRoot = std::wstring(base.substr(0, 3));
    if (driveRoot.size() == 3 && driveRoot[1] == L':') {
      std::wstring rootLabel;
      Expect("open a drive root", [&] { rootLabel = files.Open("dr", driveRoot, true); }, "ok");
      Check(rootLabel.size() == 1, "a drive root is labelled by its letter");
      Entry rootEntry;
      Expect("stat a drive root", [&] { rootEntry = files.Stat("dr", L""); }, "ok");
      Check(rootEntry.dir && rootEntry.hasSpace && rootEntry.total >= rootEntry.free, "a drive root reports its space");
      Expect("list a drive root", [&] { files.List("dr", L"", 20); }, "ok");
      Expect("a read-only drive root refuses writes", [&] { files.Create("dr", L"multitap-never.txt", false, false); }, "drive_read_only");
      files.Close("dr");
    }
  }

  // Status polls and file operations of different shares run at the same time
  // (the handle queries are made outside the share table's lock, so a stalled
  // network folder cannot hold up the others).
  {
    const std::wstring second = base + L"\\second";
    CreateDirectoryW(second.c_str(), nullptr);
    Check(WriteFileText(second + L"\\s.txt", "two"), "fixture second s.txt");
    Expect("open the second share", [&] { files.Open("s2", second, false); }, "ok");
    Expect("open the first share again", [&] { files.Open("s1", share, false); }, "ok");
    std::atomic<int> bad{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
      threads.emplace_back([&, t] {
        for (int i = 0; i < 150; ++i) {
          try {
            if (t % 2) {
              const auto status = files.StatusOf(i % 2 ? "s1" : "s2");
              if (status.deleted || status.offline) ++bad;
            } else {
              const auto data = files.Read("s2", L"s.txt", 0, 16);
              if (std::string(data.begin(), data.end()) != "two") ++bad;
              (void)files.List("s1", L"");
            }
          } catch (const std::exception& error) {
            std::printf("  thread %d: %s\n", t, error.what());
            ++bad;
          }
        }
      });
    }
    for (auto& thread : threads) thread.join();
    Check(bad == 0, "parallel status polls and operations on two shares");
    files.Close("s2");
  }

  // A file system without 128-bit file IDs (FAT, exFAT: most USB sticks and
  // SD cards answer FileIdInfo with ERROR_INVALID_PARAMETER): the share still
  // opens, works and follows its folder like any other.
  {
    Files narrow({}, [](HANDLE, FILE_ID_INFO&) {
      SetLastError(ERROR_INVALID_PARAMETER);
      return false;
    });
    const std::wstring stick = base + L"\\stick", renamed = base + L"\\stick-renamed";
    CreateDirectoryW(stick.c_str(), nullptr);
    Check(WriteFileText(stick + L"\\n.txt", "narrow"), "fixture stick n.txt");
    Expect("open a folder whose file system has no 128-bit file ID", [&] { narrow.Open("fat", stick, false); }, "ok");
    Files::Status status;
    Expect("status without a 128-bit file ID", [&] { status = narrow.StatusOf("fat"); }, "ok");
    Check(!status.deleted && !status.offline && status.label == L"stick", "a FAT folder is shared, not deleted");
    std::vector<uint8_t> read;
    Expect("read without a 128-bit file ID", [&] { read = narrow.Read("fat", L"n.txt", 0, 100); }, "ok");
    Check(std::string(read.begin(), read.end()) == "narrow", "content read from a FAT folder");
    Expect("write without a 128-bit file ID", [&] { narrow.Write("fat", L"w.txt", 0, reinterpret_cast<const uint8_t*>("w"), 1, true); }, "ok");
    Check(ReadFileText(stick + L"\\w.txt") == "w", "written into a FAT folder");
    Check(MoveFileW(stick.c_str(), renamed.c_str()) != FALSE, "rename the FAT folder on the PC");
    Expect("status after the FAT folder was renamed", [&] { status = narrow.StatusOf("fat"); }, "ok");
    Check(!status.deleted && status.label == L"stick-renamed", "the FAT share follows its folder");
    Check(DeleteFileW((renamed + L"\\n.txt").c_str()) && DeleteFileW((renamed + L"\\w.txt").c_str()), "empty the FAT folder");
    Check(RemoveDirectoryW(renamed.c_str()) != FALSE, "delete the FAT folder on the PC");
    Expect("status after the FAT folder was deleted", [&] { status = narrow.StatusOf("fat"); }, "ok");
    Check(status.deleted, "a deleted FAT folder is reported");
    narrow.Close("fat");
  }

  // A folder whose device goes away and comes back: it is looked for by itself, and only the very same folder is taken. What was
  // asked before the loss ends with the opening it was asked of.
  {
    const auto save = [](Files& to, const char* text) {
      to.Write("st", L"note.txt", 0, reinterpret_cast<const uint8_t*>(text), std::strlen(text), true);
    };
    {
      Stick stick(base + L"\\away");
      Check(WriteFileText(stick.path + L"\\note.txt", "before"), "fixture away note.txt");
      ShareBindings shares;
      const auto plain = shares.BeginOpen("st", true);
      const auto first = stick.Shared(false);
      Check(shares.Replace("st", plain, first), "a shared folder on a stick");
      Check(!stick.Asked(*first, 50) && !stick.status.offline && stick.Looks() == 0, "a folder that is there is not looked for");
      const auto queued = shares.Bind("st");
      Check(stick.Pull(), "fixture pull");
      Expect("read while the stick is out", [&] { (void)first->Read("st", L"note.txt", 0, 10); }, "drive_not_found");
      const auto asked = GetTickCount64();
      Check(!stick.Asked(*first, 4000) && stick.status.offline && !stick.status.deleted, "a pulled stick is offline, not deleted");
      const auto looks = stick.state->looks;
      Check(looks.size() == 2 && looks[0] - asked < 1000 && looks[1] - looks[0] > 2700, "it is looked for at once, and then every 3 s");
      Check(stick.state->asSomeone == std::vector<bool>(2), "with this program's own rights");
      Check(stick.Plug(), "fixture plug in");
      const auto back = stick.Asked(*first, 10000);
      Check(back && back != first, "a stick that is plugged in again comes back by itself");
      if (back) {
        Files::Status status;
        Expect("status of the returned folder", [&] { status = back->StatusOf("st"); }, "ok");
        Check(!status.offline && !status.deleted && status.label == L"away", "the returned folder is there");
        Check(shares.Replace("st", queued, back), "the returned folder takes the place of the lost one");
        Check(!shares.Current("st", queued) && shares.Bind("st").lock() == back, "answers on their way belong to the lost opening");
        Expect("a write sent before the loss", [&] { save(*queued.lock(), "late"); }, "drive_share_unknown");
        Check(ReadFileText(stick.path + L"\\note.txt") == "before", "it does not land in the returned folder");
        Expect("a new write", [&] { save(*shares.Bind("st").lock(), "after"); }, "ok");
        Check(ReadFileText(stick.path + L"\\note.txt") == "after", "a new write lands");
        Check(!first->Back("st"), "an opening that was replaced looks for nothing");
        // The returned folder is watched like the first. Closed, or opened anew by 다시 시도, before the found one is put in place:
        // it is not.
        Check(stick.Blink(*back), "fixture out and in again");
        const auto again = stick.Asked(*back, 10000);
        Check(again && again != back, "it comes back a second time");
        const auto lost = shares.Bind("st");
        shares.Revoke("st");
        Check(!shares.Replace("st", lost, again) && shares.Bind("st").expired(), "a share that was closed does not come back");
        const auto anew = shares.BeginOpen("st", true);
        Check(!shares.Replace("st", lost, again) && shares.Bind("st").lock() == anew.lock(), "nor over a new opening");
      }
      shares.RevokeAll();
      while (shares.PendingRelease()) shares.TakeRelease().reset();
    }
    // Another folder in its place is never taken, and the right one still is once it is there.
    {
      Stick stick(base + L"\\again");
      const auto lost = stick.Shared(false);
      Check(stick.Pull() && CreateDirectoryW(stick.path.c_str(), nullptr) && WriteFileText(stick.path + L"\\note.txt", "new"), "fixture recreated folder");
      Check(!stick.Asked(*lost, 500) && stick.Looks() == 1 && stick.status.offline, "a folder made again under the same name is not shared by itself");
      Expect("read while another folder is there", [&] { (void)lost->Read("st", L"note.txt", 0, 10); }, "drive_not_found");
      Expect("write while another folder is there", [&] { save(*lost, "x"); }, "drive_not_found");
      Check(ReadFileText(stick.path + L"\\note.txt") == "new", "the other folder is not touched");
      Check(DeleteFileW((stick.path + L"\\note.txt").c_str()) && RemoveDirectoryW(stick.path.c_str()) && stick.Plug(), "fixture the right folder");
      Check(stick.Asked(*lost, 10000) != nullptr, "the right folder is taken once it is there");
    }
    // The same ID with another time of its making: on FAT a folder that was deleted and made again.
    const auto narrowId = [](HANDLE, FILE_ID_INFO&) {
      SetLastError(ERROR_INVALID_PARAMETER);
      return false;
    };
    for (const bool fat : {false, true}) {
      Stick stick(base + (fat ? L"\\made-fat" : L"\\made"));
      const auto lost = fat ? stick.Shared(true, narrowId) : stick.Shared(true);
      FILETIME made{};
      Check(SetCreated(stick.path, &made, nullptr) && stick.Blink(*lost), "fixture when the folder was made");
      FILETIME other = made;
      other.dwLowDateTime ^= 0x10000000;
      Check(SetCreated(stick.path, nullptr, &other), "fixture another time");
      Check(!stick.Asked(*lost, 500) && stick.Looks() == 1 && stick.status.offline, "a folder that was made at another time is another one");
      Check(SetCreated(stick.path, nullptr, &made), "fixture its own time");
      const auto back = stick.Asked(*lost, 10000);
      Check(back != nullptr, "with its own time it is the shared one");
      if (back) Expect("a folder shared read-only comes back read-only", [&] { save(*back, "x"); }, "drive_read_only");
    }
    {
      // Another kind of ID says nothing, and where none is kept every folder has the same. A whole volume has its serial number.
      const auto wide = std::make_shared<std::atomic<bool>>(true);
      Stick stick(base + L"\\kinds");
      const auto lost = stick.Shared(false, [wide](HANDLE handle, FILE_ID_INFO& id) {
        return *wide && GetFileInformationByHandleEx(handle, FileIdInfo, &id, sizeof(id));
      });
      *wide = false;
      Check(stick.Blink(*lost) && !stick.Asked(*lost, 500) && stick.Looks() == 1, "another kind of ID is not compared");
      const auto noId = [](HANDLE, FILE_ID_INFO& id) {
        id = {};
        id.VolumeSerialNumber = 7;
        return true;
      };
      Stick none(base + L"\\none");
      const auto without = none.Shared(false, noId);
      Check(none.Blink(*without) && !none.Asked(*without, 500) && none.Looks() == 1, "a folder without an ID is not known again");
      if (base.size() > 3 && base[1] == L':') {
        Stick whole(base.substr(0, 3));
        const auto volume = whole.Shared(true, noId);
        whole.state->away = true;
        Check(volume->StatusOf("st").offline, "fixture a whole volume is away");
        whole.state->away = false;
        Check(whole.Asked(*volume, 10000) != nullptr, "a whole volume is known by its serial number");
      }
    }
    // A folder on a server is known by the ID the server gives it; the time it was made may be another one by then.
    const std::wstring served = L"\\\\localhost\\" + base.substr(0, 1) + L"$" + base.substr(2);
    const bool server = base[1] == L':' && GetFileAttributesW(served.c_str()) != INVALID_FILE_ATTRIBUTES;
    if (!server) std::printf("NOT RUN: folders on a server (no administrative share for this account: %lu)\n", GetLastError());
    if (server) {
      Stick stick(served + L"\\nas");
      const auto lost = stick.Shared(false);
      FILETIME made{};
      Check(SetCreated(stick.path, &made, nullptr) && stick.Blink(*lost), "fixture a folder on a server");
      made.dwLowDateTime ^= 0x10000000;
      Check(SetCreated(stick.path, nullptr, &made) && stick.Asked(*lost, 10000), "a folder on a server comes back with another time");
      Check(lost->MarkOf("st").empty(), "its path says which one it is");
    }
    // Opened anew after its opening ended, as when the window connects again: the folder that was shared and no other.
    for (const bool fat : {false, true}) {
      Stick stick(base + (fat ? L"\\known-fat" : L"\\known"));
      const std::function<bool(HANDLE, FILE_ID_INFO&)> ids = fat ? std::function<bool(HANDLE, FILE_ID_INFO&)>(narrowId) : nullptr;
      const auto mark = stick.Shared(false, ids)->MarkOf("st");
      const auto opened = [&](const std::string& only) {
        Files anew({}, ids);
        return Code([&] { anew.Open("st", stick.path, false, only); });
      };
      auto elsewhere = mark;
      elsewhere[0] = elsewhere[0] == '0' ? '1' : '0';
      Check(opened(mark) == "ok", "the folder that was shared is opened again");
      Check(opened(elsewhere) == "drive_not_found", "one of another volume at that path is not");
      Check(stick.Pull() && CreateDirectoryW(stick.path.c_str(), nullptr), "fixture another folder at that path");
      Check(opened(mark) == (fat ? "ok" : "drive_not_found"), "nor one of the same volume, where its IDs tell");
      Check(opened({}) == "ok", "without a mark whatever is there");
      Check(RemoveDirectoryW(stick.path.c_str()) && stick.Plug() && opened(mark) == "ok", "the right one is opened once it is there");
    }
    // A share that does not answer holds up only the thread that looks for it, which may outlive the opening.
    {
      Stick hung(base + L"\\hung");
      const auto gate = hung.state->gate = CreateEventW(nullptr, TRUE, FALSE, nullptr);
      auto lost = hung.Shared(false);
      Check(hung.Blink(*lost) && !hung.Asked(*lost, 200) && hung.Looks() == 1, "fixture a look that hangs");
      const auto before = GetTickCount64();
      for (int i = 0; i < 50; ++i) (void)lost->Back("st");
      Check(GetTickCount64() - before < 500 && hung.Looks() == 1, "nothing waits for it, and there is only one at a time");
      lost->Retire();
      lost.reset();
      Check(hung.state.use_count() == 2, "it is under way when the opening is gone");
      SetEvent(gate);
      for (int i = 0; i < 500 && hung.state.use_count() > 1; ++i) Sleep(10);
      Check(hung.state.use_count() == 1, "it ends by itself");
      HANDLE alone = INVALID_HANDLE_VALUE;
      for (int i = 0; i < 100 && alone == INVALID_HANDLE_VALUE; ++i) {
        if (i) Sleep(10);
        alone = CreateFileW(hung.path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
      }
      Check(alone != INVALID_HANDLE_VALUE, "and holds nothing of the folder it found");
      if (alone != INVALID_HANDLE_VALUE) CloseHandle(alone);
      CloseHandle(gate);
    }
    // The folder is opened with the rights of whoever asks (the desktop's user when the program runs with more).
    {
      Stick stick(base + L"\\rights");
      const auto lost = stick.Shared(false);
      Check(ImpersonateSelf(SecurityImpersonation) != FALSE, "fixture a thread that acts for somebody");
      const bool found = stick.Blink(*lost) && stick.Asked(*lost, 10000);
      Check(RevertToSelf() && found && stick.state->asSomeone == std::vector<bool>{true}, "the look acts for the same one");
    }
    // The old handle works again (a network share that only stuttered): nothing takes its place.
    {
      Stick stutter(base + L"\\stutter");
      const auto opening = stutter.Shared(false);
      stutter.state->away = true;
      Check(!stutter.Asked(*opening, 0) && stutter.status.offline, "a share that stutters is offline");
      stutter.state->away = false;
      stutter.state->dead.clear();
      Check(!stutter.Asked(*opening, 300) && !stutter.status.offline, "its own handle goes on");
    }
    // Which errors of the handle mean that the device is gone.
    for (const auto& [error, offline] : std::vector<std::pair<DWORD, bool>>{
             {ERROR_DEVICE_NOT_CONNECTED, true}, {ERROR_NOT_READY, true}, {ERROR_NETNAME_DELETED, true}, {ERROR_UNEXP_NET_ERR, true},
             {ERROR_FILE_INVALID, true}, {ERROR_WRONG_DISK, true}, {ERROR_DEVICE_REMOVED, true}, {ERROR_ACCESS_DENIED, false}, {ERROR_SEM_TIMEOUT, false}}) {
      Stick stick(base + L"\\errors");
      stick.state->error = error;
      const auto opening = stick.Shared(false);
      stick.state->away = true;
      const bool told = opening->StatusOf("st").offline;
      if (told != offline) std::printf("  error %lu: offline %d\n", error, told);
      Check(told == offline, "an error of the folder's handle");
    }
  }

  RemoveTree(L"\\\\?\\" + base + L"\\wide");  // deeper than MAX_PATH: long form
  RemoveTree(base);
  std::printf("%d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
