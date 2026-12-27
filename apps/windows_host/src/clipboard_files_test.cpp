// Received clipboard files on disk: what the
// Host's worker creates and removes for a transfer is opened relative to a folder
// handle it holds, so a link that another program of the same account puts in
// between is refused or removed as a link, never followed; an elevated worker
// labels its folders High. The files a person copied are looked at and opened with
// that person's ordinary token (SelectionScope), and nothing else is. Everything
// happens in a new folder under %TEMP%; the clipboard, a window station and other
// processes are not used.
// --drive-letter (by hand, as an administrator's ordinary program) shows what
// Windows itself does with a drive letter of the ordinary sign-in: it connects a
// free one to a folder of its own, starts itself once more as an administrator,
// hidden (Windows asks first where it is set to), and takes the letter away again.
#include "clipboard_worker.hpp"
#include "worker_token.hpp"
#include <aclapi.h>
#include <sddl.h>
#include <shellapi.h>
#include <winioctl.h>
#include <cstring>
#include <iostream>
using namespace host;
namespace {
unsigned checks = 0;
void require(bool value, const char* reason) { ++checks; if (!value) throw std::runtime_error(reason); }
void write(const std::filesystem::path& path, const std::string& text) { std::ofstream file(path, std::ios::binary); file << text; }
std::string read(const std::filesystem::path& path) { std::ifstream file(path, std::ios::binary); return std::string((std::istreambuf_iterator<char>(file)), {}); }
// A junction (no privilege needed, unlike a symbolic link).
bool junction(const std::filesystem::path& link, const std::filesystem::path& to) {
  if (!CreateDirectoryW(link.c_str(), nullptr)) return false;
  WinHandle h(CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  if (h.value == INVALID_HANDLE_VALUE) return false;
  const std::wstring substitute = L"\\??\\" + to.wstring(); const USHORT bytes = USHORT(substitute.size() * sizeof(wchar_t));
  std::vector<BYTE> buffer(16 + bytes + 2 * sizeof(wchar_t), 0);
  const auto put16 = [&](size_t at, USHORT value) { std::memcpy(buffer.data() + at, &value, 2); };
  const ULONG tag = IO_REPARSE_TAG_MOUNT_POINT; std::memcpy(buffer.data(), &tag, 4); put16(4, USHORT(buffer.size() - 8));
  put16(8, 0); put16(10, bytes); put16(12, USHORT(bytes + sizeof(wchar_t))); put16(14, 0);
  std::memcpy(buffer.data() + 16, substitute.data(), bytes);
  DWORD returned = 0; return DeviceIoControl(h.value, FSCTL_SET_REPARSE_POINT, buffer.data(), DWORD(buffer.size()), nullptr, 0, &returned, nullptr) != FALSE;
}
bool reparse(const std::filesystem::path& path) { const DWORD a = GetFileAttributesW(path.c_str()); return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT); }
const std::string abcDigest = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
// The mandatory label of [path]: 0 none, otherwise its RID (0x3000 High).
DWORD label(const std::filesystem::path& path) {
  PACL sacl = nullptr; PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, LABEL_SECURITY_INFORMATION, nullptr, nullptr, nullptr, &sacl, &descriptor) != ERROR_SUCCESS) return DWORD(-1);
  DWORD rid = 0;
  for (DWORD i = 0; sacl && i < sacl->AceCount; ++i) {
    void* raw = nullptr; if (!GetAce(sacl, i, &raw) || static_cast<ACE_HEADER*>(raw)->AceType != SYSTEM_MANDATORY_LABEL_ACE_TYPE) continue;
    const PSID sid = &static_cast<SYSTEM_MANDATORY_LABEL_ACE*>(raw)->SidStart; rid = *GetSidSubAuthority(sid, *GetSidSubAuthorityCount(sid) - 1);
  }
  LocalFree(descriptor); return rid;
}

void receiveAndExpire(const std::filesystem::path& base) {
  const auto parent = base / L"storage";
  clip::Storage storage(parent);
  std::vector<std::filesystem::path> paths;
  { clip::FileReceiver receiver(parent, {{L"received.bin", 3}}); receiver.append(0, 0, {'a', 'b', 'c'}); receiver.finish(0, abcDigest); paths = receiver.commit(); }
  require(read(paths[0]) == "abc", "A received file lost its bytes");
  require(read(paths[0].wstring() + L":Zone.Identifier").find("ZoneId=3") != std::string::npos, "A received file lacks the Internet-zone mark");
  const bool elevated = clip::processAboveMedium();
  if (elevated) require(label(paths[0].parent_path()) == SECURITY_MANDATORY_HIGH_RID && label(parent) == SECURITY_MANDATORY_HIGH_RID, "An elevated worker's transfer folder is not labelled High");
  else require(label(paths[0].parent_path()) == 0 && label(parent) == 0, "A medium process labelled its transfer folder");
  require(clip::expireFiles(parent, paths) && !std::filesystem::exists(paths[0].parent_path()), "A received transfer did not expire");
  // A cancelled transfer leaves nothing.
  { clip::FileReceiver receiver(parent, {{L"partial.bin", 3}}); receiver.append(0, 0, {'a'}); receiver.cancel(); }
  require(std::filesystem::is_empty(parent), "A cancelled transfer left files");
  // A transfer folder swapped for a junction after the commit: expiry refuses it, the target survives.
  { clip::FileReceiver receiver(parent, {{L"kept.bin", 3}}); receiver.append(0, 0, {'a', 'b', 'c'}); receiver.finish(0, abcDigest); paths = receiver.commit(); }
  const auto root = paths[0].parent_path(), moved = base / L"elsewhere";
  require(MoveFileExW(root.c_str(), moved.c_str(), 0) != FALSE && junction(root, moved), "Junction fixture unavailable");
  require(!clip::expireFiles(parent, paths) && read(moved / L"kept.bin") == "abc", "Expiry followed a junction in place of its transfer folder");
  require(RemoveDirectoryW(root.c_str()) != FALSE, "Junction fixture cleanup");
  // A folder tree: received relative to the held transfer folder; a discarded one leaves nothing.
  {
    clip::Bounds bounds;
    std::vector<clip::Item> items(3);
    items[0].kind = "dir"; items[0].name = L"a";
    items[1].kind = "dir"; items[1].name = L"a\\b";
    items[2].kind = "file"; items[2].name = L"a\\b\\c.txt"; items[2].size = 3;
    clip::Incoming incoming("tree", items, parent, &storage, {}, bounds);
    const auto staging = incoming.stagingRoot();
    require(std::filesystem::is_directory(staging / L"a" / L"b"), "A received tree's folders were not created");
    incoming.append(0, 0, {'a', 'b', 'c'}); incoming.finish(0, abcDigest);
    require(read(staging / L"a" / L"b" / L"c.txt") == "abc", "A received tree file lost its bytes");
  }
  for (const auto& entry : std::filesystem::directory_iterator(parent)) if (entry.path().filename().wstring().rfind(L"transfer-", 0) == 0) throw std::runtime_error("A discarded tree left its transfer folder");
  // expireTree with a junction in place of a listed folder: refused, the target survives.
  {
    const auto tree = parent / L"transfer-0123456789abcdef0123456789abcdef";
    std::filesystem::create_directories(tree);
    const auto outside = base / L"outside"; std::filesystem::create_directories(outside / L"b"); write(outside / L"b" / L"c.txt", "outside");
    require(junction(tree / L"a", outside), "Junction fixture unavailable");
    std::vector<clip::TreeEntry> nodes(3);
    nodes[0].relative = L"a"; nodes[0].directory = true; nodes[1].relative = L"a\\b"; nodes[1].directory = true; nodes[2].relative = L"a\\b\\c.txt";
    require(!clip::expireTree(parent, tree, nodes) && read(outside / L"b" / L"c.txt") == "outside", "Tree expiry followed a junction");
    // An unfinished folder with a junction inside is removed with the junction itself; what it pointed to stays.
    require(clip::Storage::removeWithoutFollowing(tree, 0) && !std::filesystem::exists(tree) && read(outside / L"b" / L"c.txt") == "outside", "Removing a folder followed a junction inside it");
  }
  // A read-only file in nested folders is removed too.
  {
    const auto tree = parent / L"transfer-fedcba9876543210fedcba9876543210";
    std::filesystem::create_directories(tree / L"x" / L"y"); write(tree / L"x" / L"y" / L"z.bin", "z");
    SetFileAttributesW((tree / L"x" / L"y" / L"z.bin").c_str(), FILE_ATTRIBUTE_READONLY);
    require(clip::removeWithoutFollowing(parent, tree.filename().wstring()) && !std::filesystem::exists(tree), "A plain folder tree was not removed");
  }
  require(std::filesystem::is_empty(parent), "Storage fixture left files");
}

bool gone(const std::filesystem::path& path) { return GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES; }
bool ownToken() { HANDLE raw = nullptr; if (!OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &raw)) return true; CloseHandle(raw); return false; }
template <class F> std::string reasonOf(F operation) { try { operation(); } catch (const std::exception& failure) { return failure.what(); } return {}; }
const std::string unavailable = "clipboard_selected_file_unavailable";
// The permissions of a file or a folder of this test, in SDDL. 0x1: read data, or list a folder.
void permissions(const std::filesystem::path& path, const wchar_t* text) {
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  require(ConvertStringSecurityDescriptorToSecurityDescriptorW(text, SDDL_REVISION_1, &descriptor, nullptr) != FALSE, "Permissions fixture");
  const BOOL set = SetFileSecurityW(path.c_str(), DACL_SECURITY_INFORMATION, descriptor); LocalFree(descriptor);
  require(set != FALSE, "Permissions fixture");
}
// What a person copies in these checks: Folder and one.txt.
constexpr size_t manyFiles = 600;
std::string bigText() { std::string text(clip::formatsChunkBytes * clip::readAheadChunks + 5000, ' '); for (size_t at = 0; at < text.size(); ++at) text[at] = char(at % 251); return text; }
void selection(const std::filesystem::path& folder) {
  std::filesystem::create_directories(folder / L"Folder" / L"Deep"); std::filesystem::create_directories(folder / L"picture.png");
  write(folder / L"Folder" / L"big.bin", bigText()); write(folder / L"Folder" / L"Deep" / L"note.txt", "abc"); write(folder / L"one.txt", "abc");
  for (size_t at = 0; at < manyFiles; ++at) write(folder / L"Folder" / (L"many" + std::to_wstring(at)), "");
}
template <class Read> std::string whole(uint64_t size, Read read) {
  std::string text; while (text.size() < size) { const auto piece = read(size_t(std::min<uint64_t>(size - text.size(), clip::formatsChunkBytes))); text.append(piece.begin(), piece.end()); } return text;
}
// Everything the library does with such a copy in the folder [files]. [off]: whether the scope is off, asked after every step and inside
// the callbacks. [entered]: how often it was put on so far; never for files of this process ([ours]).
void readSelection(const std::filesystem::path& files, bool ours, const std::function<bool()>& off, const std::function<int()>& entered) {
  const auto bounds = clip::Bounds::scale(); int before = entered();
  const auto times = [&](int least, const char* reason) { const int now = entered(); require(off() && (ours ? now == before : now >= before + least), reason); before = now; };
  const auto digestOf = [](const std::string& text) { return clipboardDigest(std::vector<uint8_t>(text.begin(), text.end())); };
  // The walk, then the identity of every entry; both call back every 256 entries.
  size_t told = 0; clip::TreeScanControl control; control.ours = ours;
  const auto callback = [&](size_t) { ++told; require(off(), "A callback ran with the person's token"); };
  control.progress = callback;
  auto scan = clip::scanTree({files / L"Folder", files / L"one.txt"}, bounds, control);
  require(told >= 2 && scan.files == manyFiles + 3 && scan.ours == ours, "The walk of a copy"); times(4, "The walk's looks at a copy");
  told = 0; const auto offer = clip::SourceOffer::fromScan("person", std::move(scan), callback);
  require(told >= 2, "The identities of a copy"); times(int(manyFiles) + 5, "The looks at the identities of a copy");
  // A pull: put on for the first look, for every block that is read, and for the last check.
  for (size_t ordinal = 0; ordinal < offer->fileCount(); ++ordinal) {
    const auto& name = offer->items()[offer->entryOfFile(ordinal)].name; const bool big = name == L"Folder\\big.bin"; if (!big && name != L"one.txt") continue;
    const auto text = big ? bigText() : std::string("abc"); const auto reader = offer->open(ordinal, 0); times(1, "The opening of a pulled file");
    require(whole(reader->size(), [&](size_t count) { require(off(), "A pulled file is read on with the person's token"); return reader->next(count); }) == text, "The bytes of a pulled file");
    times(big ? 2 : 1, "The reading of a pulled file");
    require(reader->digest() == digestOf(text), "The digest of a pulled file"); times(1, "The last check of a pulled file");
  }
  // The pairs without the paste-pull profile: single files, and a folder tree.
  clip::FileSource source(files / L"one.txt", ours); times(1, "The opening of a sent file");
  require(whole(source.description().size, [&](size_t count) { return source.next(count); }) == "abc", "The bytes of a sent file"); times(1, "The reading of a sent file");
  require(source.digest() == digestOf("abc"), "The digest of a sent file"); times(1, "The last check of a sent file");
  clip::Snapshot snapshot; snapshot.files = {files / L"Folder", files / L"one.txt"}; if (ours) snapshot.staged = std::make_shared<clip::StagedSource>();
  const auto outgoing = clip::Outgoing::capture(snapshot, bounds); require(outgoing && outgoing->dataCount() == manyFiles + 3, "The capture of a sent folder"); times(6, "The looks at a sent folder");
  for (size_t ordinal = 0; ordinal < outgoing->dataCount(); ++ordinal) {
    const auto size = outgoing->data(ordinal).size; const auto text = !size ? std::string() : size == 3 ? std::string("abc") : bigText(); uint64_t at = 0;
    require(whole(size, [&](size_t count) { auto piece = outgoing->read(ordinal, at, count); at += piece.size(); return piece; }) == text && outgoing->digest(ordinal) == digestOf(text), "A file of a sent folder");
    times(2, "The opening of a file of a sent folder");
  }
}
// Stands in for the person's token: what the person copied is there only while the scope is on (a junction that comes and goes), so a look
// outside it finds nothing; a file found by its identity instead is missed in the count.
struct PersonOnly {
  const std::filesystem::path link, real; int entered = 0; bool on = false, refuses = false;
  PersonOnly(const std::filesystem::path& where, const std::filesystem::path& what) : link(where), real(what) {
    clip::setSelectionScopeForTesting([this] {
      if (refuses) return false;
      require(!on && junction(link, real), "The person's token was put on twice"); ++entered; return on = true;
    }, [this] { on = false; RemoveDirectoryW(link.c_str()); SetLastError(ERROR_SUCCESS); });  // (not the error an opening ended with)
  }
  ~PersonOnly() { clip::setSelectionScopeForTesting({}, {}); }
  bool off() const { return !on && gone(link); }
};
void selectedFiles(const std::filesystem::path& base) {
  const auto real = base / L"person", link = base / L"letter"; const auto bounds = clip::Bounds::scale(); selection(real);
  {
    PersonOnly person(link, real); const auto off = [&] { return person.off(); }; const auto entered = [&] { return person.entered; };
    readSelection(link, false, off, entered);
    // A small copy and a large one. One that cannot be walked is not small either: it is announced, and its paste is told the reason.
    require(clip::treeFitsWithin({link / L"one.txt"}, bounds, 256, 1024) && !clip::treeFitsWithin({link / L"Folder"}, bounds, 256, 1ull << 30) && off(), "The probe of a small copy");
    require(!clip::treeFitsWithin({link / L"not there.txt"}, bounds, 256, 1024) && reasonOf([&] { clip::scanTree({link / L"not there.txt"}, bounds); }) == unavailable && off(), "A file that has gone counts as a small copy");
    const auto deep = L"Folder\\Deep"; permissions(real / deep, L"D:P(D;;0x1;;;WD)(A;OICI;FA;;;WD)");
    const bool fits = clip::treeFitsWithin({link / deep}, bounds, 256, 1024); const auto reason = reasonOf([&] { clip::scanTree({link / deep}, bounds); });
    permissions(real / deep, L"D:P(A;OICI;FA;;;WD)");
    require(!fits && reason == "clipboard_file_locked" && off(), "A folder nobody may list counts as a small copy, or its reason is lost");
    // The other looks: a folder with a picture's name is no picture, and whether the clipboard still holds what was received.
    require(!clip::preferImageOverFiles({link / L"picture.png"}, true) && clip::filesHoldContent({link / L"one.txt"}, {{L"one.txt", 3}}, {abcDigest}) && off(), "The other looks at a copy");
    // Staged virtual files and everything received are this process's own.
    const int before = person.entered; readSelection(real, true, off, entered); std::filesystem::create_directory(base / L"received"); receiveAndExpire(base / L"received");
    require(person.entered == before, "This process's own files were opened with the person's token");
    // Windows does not take the token: nothing is read, although this process could (the files are there for it).
    person.refuses = true;
    for (const auto& refused : {reasonOf([&] { clip::scanTree({real / L"one.txt"}, bounds); }), reasonOf([&] { clip::FileSource source(real / L"one.txt"); }), reasonOf([&] { clip::SourceOffer::capture("refused", {real / L"Folder"}, bounds); })})
      require(refused == unavailable, "A copy was read without the person's token");
    require(!clip::treeFitsWithin({real / L"one.txt"}, bounds, 256, 1024) && !clip::filesHoldContent({real / L"one.txt"}, {{L"one.txt", 3}}, {abcDigest}), "A copy was looked at without the person's token");
  }
  // A real token on the thread (this process's own, the only one here), and none in the callbacks.
  HANDLE raw = nullptr; require(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &raw) != FALSE, "Own token"); const WinHandle own(raw);
  const auto copy = [&](SECURITY_IMPERSONATION_LEVEL level) { HANDLE made = nullptr; require(DuplicateTokenEx(own.value, TOKEN_QUERY | TOKEN_IMPERSONATE, nullptr, level, TokenImpersonation, &made) != FALSE, "Own token's copy"); return WinHandle(made); };
  struct Unset { ~Unset() { clip::setSelectionToken(nullptr); } } unset;
  {
    const auto token = copy(SecurityImpersonation); clip::setSelectionToken(token.value); bool other = false;
    { const clip::SelectionScope scope; { const clip::SelectionScope inner; require(!ownToken(), "The token was not put on"); } require(!ownToken(), "A scope inside another one took the token off"); std::thread([&] { other = ownToken(); }).join(); }
    require(ownToken() && other, "The token stayed on, or was put on another thread");
    { const clip::SelectionScope scope(true); require(ownToken(), "This process's own files are opened with the person's token"); }
    int asked = 0; readSelection(real, false, ownToken, [&] { return asked += 1000; });  // (how often is not known here)
  }
  // One for looking at only (all that a worker could get by itself), and one that is gone: nothing is read.
  { const auto token = copy(SecurityIdentification); clip::setSelectionToken(token.value); require(reasonOf([&] { clip::scanTree({real / L"one.txt"}, bounds); }) == unavailable && ownToken(), "A token for looking at only opened a file"); }
  { WinHandle token = copy(SecurityImpersonation); clip::setSelectionToken(token.value); token = WinHandle(); require(reasonOf([&] { clip::scanTree({real / L"one.txt"}, bounds); }) == unavailable && ownToken(), "A token that is gone opened a file"); }
}

// ---- --drive-letter ------------------------------------------------------------------------------
WinHandle processToken(HANDLE process) { HANDLE raw = nullptr; require(OpenProcessToken(process, TOKEN_QUERY | TOKEN_DUPLICATE, &raw) != FALSE, "A process's token"); return WinHandle(raw); }
// The administrator's half: a worker with the full token, given the ordinary one of the other half as the service gives it.
void letterAdministrator(DWORD other, const std::filesystem::path& letter, const std::filesystem::path& base) {
  const WinHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, other)); const auto ordinary = processToken(process.value), own = processToken(GetCurrentProcess());
  const auto bounds = clip::Bounds::scale(); const auto away = letter / L"one.txt", closed = base / L"person" / L"closed", storage = base / L"storage";
  require(clip::processAboveMedium() && workerTokenValue<TOKEN_ELEVATION_TYPE>(own.value, TokenElevationType) == TokenElevationTypeFull, "This half does not run with the full token");
  // What it makes here the other half may not take away.
  struct Cleanup { std::filesystem::path a, b; ~Cleanup() { std::error_code ignored; std::filesystem::remove_all(a, ignored); std::filesystem::remove_all(b, ignored); } } cleanup{closed, storage};
  const auto walk = [&](const std::filesystem::path& path) { return reasonOf([&] { clip::scanTree({path}, bounds); }); };
  require(gone(away) && walk(away) == unavailable, "The full token has the letter of the ordinary sign-in");
  // By itself a worker gets the ordinary token for looking at only.
  { const WinHandle linked(workerTokenValue<TOKEN_LINKED_TOKEN>(own.value, TokenLinkedToken).LinkedToken); clip::setSelectionToken(linked.value); require(walk(away) == unavailable, "A worker gets the ordinary token by itself"); }
  const auto person = ordinaryWorkerToken(ordinary.value); require(person.value != nullptr, "The other half has no ordinary token"); clip::setSelectionToken(person.value);
  int asked = 0; readSelection(letter, false, [&] { return ownToken() && gone(away); }, [&] { return asked += 1000; });
  // What only an administrator may open is not handed out: this process could read it.
  const wchar_t* administrators = L"D:P(A;OICI;FA;;;BA)(A;OICI;FA;;;SY)";
  std::filesystem::create_directory(closed); write(closed / L"file.txt", "abc"); permissions(closed / L"file.txt", administrators); permissions(closed, administrators);
  require(read(closed / L"file.txt") == "abc" && walk(closed) == "clipboard_file_locked" && walk(letter / L"closed") == "clipboard_file_locked", "A folder for administrators only was walked");
  require(!reasonOf([&] { clip::FileSource source(closed / L"file.txt"); }).empty() && !reasonOf([&] { clip::SourceOffer::capture("closed", {closed / L"file.txt"}, bounds)->open(0, 0); }).empty(), "A file for administrators only was opened");
  // Everything received stays this process's own, and the ordinary token may read it (whether the clipboard still holds it).
  std::filesystem::create_directory(storage); receiveAndExpire(storage);
  clip::Storage kept(storage / L"kept"); clip::FileReceiver receiver(storage / L"kept", {{L"received.bin", 3}}); receiver.append(0, 0, {'a', 'b', 'c'}); receiver.finish(0, abcDigest);
  require(clip::filesHoldContent(receiver.commit(), {{L"received.bin", 3}}, {abcDigest}), "What was received is not readable with the ordinary token");
  clip::setSelectionToken(nullptr);
}
int driveLetter(const std::filesystem::path& base) {
  if (workerTokenValue<TOKEN_ELEVATION_TYPE>(processToken(GetCurrentProcess()).value, TokenElevationType) != TokenElevationTypeLimited) { std::cerr << "nothing shown: this program does not run with the ordinary token of an administrator\n"; return 2; }
  const auto folder = base / L"person"; selection(folder);
  struct Letter { std::wstring name, target; ~Letter() { if (!name.empty()) DefineDosDeviceW(DDD_REMOVE_DEFINITION | DDD_EXACT_MATCH_ON_REMOVE | DDD_NO_BROADCAST_SYSTEM, name.c_str(), target.c_str()); } } letter;
  for (wchar_t at = L'Z'; at > L'D' && letter.name.empty(); --at) {
    const std::wstring name{at, L':'}; wchar_t known[MAX_PATH];
    if (!QueryDosDeviceW(name.c_str(), known, MAX_PATH) && GetLastError() == ERROR_FILE_NOT_FOUND && DefineDosDeviceW(DDD_NO_BROADCAST_SYSTEM, name.c_str(), folder.c_str())) { letter.target = folder.wstring(); letter.name = name; }
  }
  require(!letter.name.empty() && !gone(letter.name + L"\\one.txt"), "No letter could be connected");
  const auto program = executablePath(), arguments = L"--drive-letter-administrator " + std::to_wstring(GetCurrentProcessId()) + L" " + letter.name + L" \"" + base.wstring() + L"\"";
  SHELLEXECUTEINFOW start{sizeof(start)}; start.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC; start.lpVerb = L"runas"; start.lpFile = program.c_str(); start.lpParameters = arguments.c_str(); start.nShow = SW_HIDE;
  require(ShellExecuteExW(&start) && start.hProcess, "The administrator's half was not started"); const WinHandle other(start.hProcess); DWORD code = 1;
  const bool ended = WaitForSingleObject(other.value, 120000) == WAIT_OBJECT_0 && GetExitCodeProcess(other.value, &code);
  std::cout << read(base / L"said.txt"); require(ended && !code, "The administrator's half failed"); return 0;
}
}

int wmain(int argc, wchar_t** argv) {
  try {
    if (argc == 5 && std::wstring(argv[1]) == L"--drive-letter-administrator") {
      const std::filesystem::path base(argv[4]); const auto reason = reasonOf([&] { letterAdministrator(DWORD(_wtol(argv[2])), std::wstring(argv[3]) + L"\\", base); });
      write(base / L"said.txt", reason.empty() ? "{\"kind\":\"clipboard-files-drive-letter\",\"checks\":" + std::to_string(checks) + ",\"fullTokenSeesTheLetter\":false,\"copyReadWithOrdinaryToken\":true,\"administratorsFilesRefused\":true}\n" : reason + "\n"); return reason.empty() ? 0 : 1;
    }
    const auto base = std::filesystem::temp_directory_path() / (L"multitap-clipboard-files-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    require(CreateDirectoryW(base.c_str(), nullptr) != FALSE, "Fixture folder");
    struct Cleanup { std::filesystem::path base; ~Cleanup() { std::error_code ignored; std::filesystem::remove_all(base, ignored); } } cleanup{base};
    if (argc == 2 && std::wstring(argv[1]) == L"--drive-letter") return driveLetter(base);
    receiveAndExpire(base);
    selectedFiles(base);
    std::cout << "{\"kind\":\"clipboard-files-relative\",\"checks\":" << checks << ",\"elevated\":" << (clip::processAboveMedium() ? "true" : "false") << ",\"clipboardTouched\":false}\n";
    return 0;
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
