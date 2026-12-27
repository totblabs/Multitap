#pragma once
// drive-v1 (docs/drive-redirection.md): the PC side of streaming drive
// redirection. Pure Win32, no Flutter types, so it is tested natively
// (apps/windows_host MultitapClientDriveFilesTest).
//
// Every path the VM names is relative to a share root the user picked. The
// root is resolved to its final path once; every operation re-validates the
// relative path (plain Windows file-name segments only), refuses any existing
// component below the root that is a link (a name-surrogate reparse point:
// symbolic link, junction, mount point) and checks that the object it opened
// still lies under the root's final path before changing anything. Cloud
// placeholders (OneDrive) are not name surrogates and work as files.
// The caller decides whose token the calling thread runs with (the channel
// adapter impersonates the desktop user; see drive_channel.h).
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace multitap::drive {

// A failed operation; what() is one fixed drive_* code.
class Failure : public std::runtime_error {
 public:
  explicit Failure(const char* code, DWORD win32 = 0) : std::runtime_error(code), win32_(win32) {}
  // The Win32 error behind the code (0: none), for diagnostics only.
  DWORD win32() const { return win32_; }

 private:
  DWORD win32_;
};

// The marks of a file that cross to the desktop, Windows' own bits: READONLY, HIDDEN, SYSTEM and ARCHIVE. A folder shows HIDDEN
// and SYSTEM and is given only HIDDEN: SYSTEM and READONLY are what makes Explorer follow a folder's desktop.ini.
constexpr uint32_t kFileMarks = 0x27, kFolderMarks = 0x06, kFolderGiven = 0x02;
// What a file shows besides when its contents are not on this PC but only with OneDrive and the like: OFFLINE and
// RECALL_ON_DATA_ACCESS. Reading it fetches them, so the desktop's Explorer must not do that just for a picture of it. Never given.
constexpr uint32_t kFileOnline = 0x401000;
// The marks above among a file's or a folder's attributes.
uint32_t MarksOf(DWORD attributes);

struct Entry {
  std::wstring name;
  bool dir = false;
  uint64_t size = 0;
  int64_t modified = 0, created = 0;  // ms since the Unix epoch, >= 0
  int modifiedTicks = 0, createdTicks = 0;  // the 100 ns steps inside that ms
  bool readOnly = false;
  uint32_t attributes = 0;  // MarksOf
  bool hasSpace = false;  // the share root only
  uint64_t free = 0, total = 0;
};

// What Touch gives a file beside its contents; what is not named stays as it is.
struct Change {
  std::optional<int64_t> modified, created;  // ms since the Unix epoch
  int modifiedTicks = 0, createdTicks = 0;   // and the 100 ns steps inside that ms
  std::optional<uint32_t> attributes;        // the marks it has then, among kFileMarks (a folder: kFolderGiven)
};

constexpr size_t kMaxNameUnits = 255, kMaxPathUnits = 1024, kMaxDepth = 64;
constexpr size_t kMaxListEntries = 20000;
constexpr uint32_t kMaxChunk = 262144;

// One plain Windows file name (the rule of server/src/drive.mjs safeDriveName).
bool SafeName(const std::wstring& name, size_t max = kMaxNameUnits);
// A name Explorer reads as instructions rather than as a document: folder
// customisation (desktop.ini), shortcuts and shell commands (*.lnk, *.url,
// *.scf), libraries and search connectors, autorun.inf. The remote desktop may
// not create, overwrite or rename anything to such a name in a shared folder
// (drive_denied): opening the folder on the PC would otherwise act on them.
bool ShellMetadataName(const std::wstring& name);
// '' or 1..64 safe segments joined with '/', <= 1024 units; throws
// Failure("drive_invalid_path").
std::vector<std::wstring> Segments(const std::wstring& path);
// The fixed code of a Win32 error.
const char* CodeFor(DWORD error);
std::wstring Utf8ToWide(const std::string& text);  // throws on invalid UTF-8
std::string WideToUtf8(const std::wstring& text);

// Fixtures for a folder whose device is away: the error its handle answers with (0: Windows is asked), and what runs on the thread
// that looks for it just before it opens anything.
struct Away {
  std::function<DWORD(HANDLE)> error;
  std::function<void()> looking;
};

class Files {
 public:
  // Optional fixture interleaving after rename handles have been checked, the
  // 128-bit file ID query (FileIdInfo; false where the file system keeps
  // none), fixture interleaving while a write or a creation holds its
  // parent folder, and a device that is away. The production channel uses
  // the defaults.
  explicit Files(std::function<void()> beforeRename = {}, std::function<bool(HANDLE, FILE_ID_INFO&)> wideIdOf = {}, std::function<void()> parentPinned = {}, Away away = {})
      : beforeRename_(std::move(beforeRename)), wideIdOf_(std::move(wideIdOf)), parentPinned_(std::move(parentPinned)), away_(std::move(away)) {}
  // Registers (or replaces) a share: an existing, accessible directory.
  // Returns a default label for it (its leaf name, or the drive letter).
  // With `only` (MarkOf of an opening before) another folder that has the
  // path by now is not opened: drive_not_found.
  std::wstring Open(const std::string& share, const std::wstring& path, bool readOnly, const std::string& only = {});
  // What tells, once this opening has ended, whether the share's path still
  // leads to the same folder: the serial number of its volume (another stick
  // can have the letter by then) and its ID where the file system keeps lasting
  // ones (NTFS, ReFS). Elsewhere an ID is only a place on the disk (FAT) or new
  // with every opening (some virtual drives). Empty for a folder on a server:
  // there the path itself says which one it is.
  std::string MarkOf(const std::string& share) const;
  void Close(const std::string& share);
  bool Has(const std::string& share) const;
  // A channel binds one Files instance to one opening of a share. A
  // superseded instance never serves a new opening, even with the same id.
  // Revocation on the platform thread must not close a network handle there.
  void Retire() noexcept { retired_.store(true); }
  bool Retired() const noexcept { return retired_.load(); }

  // Where the shared folder stands now. The share follows the folder itself
  // (a handle opened at Open with share-all, whose file ID is checked), not the
  // path: a rename or move on the PC changes `path`/`label`; a deleted (or
  // recycled) folder is `deleted` and every later operation fails
  // drive_not_found. A recreated folder of the same name is never picked up.
  struct Status {
    bool deleted = false;
    // The folder's device is gone (a pulled USB stick, a network share that
    // dropped): its handle answered "device not connected" and the like. Every
    // operation fails drive_not_found meanwhile; the share keeps its drive
    // letter in the VM. Back() brings the same folder back once it is there
    // again, Open() whatever folder the path has then.
    bool offline = false;
    std::wstring path;   // the folder's current path (no \\?\ prefix)
    std::wstring label;  // its current leaf name, or the drive letter
  };
  Status StatusOf(const std::string& share);

  // The folder of an offline share, once it is there again: a new opening of
  // it, which takes the place of this one (ShareBindings::Replace); null until
  // then. A handle never comes back when its device does. Only the very same
  // folder is taken, at the path it had last: the same volume and file ID and,
  // on a disk of this PC, made at the same time. Never waits: a thread of its
  // own looks for it, at most every 3 s and with the rights the calling thread
  // has now.
  std::shared_ptr<Files> Back(const std::string& share);

  // `write`: only when the file could be written now, else as Write() would fail. Nothing of it changes and no handle is kept. Of a
  // file that is online-only this cannot be asked: Windows may have to fetch one that is opened to be written.
  Entry Stat(const std::string& share, const std::wstring& path, bool write = false);
  std::vector<Entry> List(const std::string& share, const std::wstring& path, size_t max = kMaxListEntries);
  std::vector<uint8_t> Read(const std::string& share, const std::wstring& path, uint64_t offset, uint32_t length);
  // Write and Create (of a file) give the file a Mark-of-the-Web (an Internet
  // zone Zone.Identifier stream) before any content lands, so SmartScreen and
  // Office Protected View treat what the remote desktop wrote as downloaded.
  // A volume without named streams (FAT, exFAT) has no place for the mark.
  void Write(const std::string& share, const std::wstring& path, uint64_t offset, const uint8_t* data, size_t size, bool truncate);
  // Sets a file's length exactly (shrink truncates, grow zero-fills).
  void SetSize(const std::string& share, const std::wstring& path, uint64_t size);
  // FlushFileBuffers on a file; the root, a directory and a read-only share
  // are a successful no-op.
  void Flush(const std::string& share, const std::wstring& path);
  // `attributes`: the marks a new file or folder is made with.
  void Create(const std::string& share, const std::wstring& path, bool dir, bool truncate, std::optional<uint32_t> attributes = {});
  void Rename(const std::string& share, const std::wstring& path, const std::wstring& to, bool replace);
  void Delete(const std::string& share, const std::wstring& path);
  // What Delete would answer now, with nothing deleted: a file a program here has open or runs (drive_busy,
  // drive_denied), a folder with something in it (drive_not_empty), no right to it (drive_denied).
  void Deletable(const std::string& share, const std::wstring& path);
  // Answers what the file has then: a volume may keep less than was asked for (FAT: times to 2 s). A folder has no times to give.
  Entry Touch(const std::string& share, const std::wstring& path, const Change& change);

 private:
  struct Look;
  struct Root {
    std::wstring final;   // GetFinalPathNameByHandle of the root, e.g. \\?\C:\Data or \\?\C:\ .
    std::wstring prefix;  // final with exactly one trailing backslash
    bool readOnly = false;
    bool deleted = false;
    bool offline = false;
    DWORD offlineError = 0;
    std::shared_ptr<void> handle;  // the root directory, open for the share's life
    // Its identity: the volume serial and the 128-bit file ID where the file
    // system keeps one (NTFS, ReFS); FAT and exFAT keep none (wideId false),
    // so there the 64-bit file index every file system gives.
    FILE_ID_INFO id{};
    bool wideId = true;
    FILETIME created{};
    std::shared_ptr<Look> look;  // while it is offline: the last look for it
    bool SameFolder(const Root& other) const;
  };
  static std::string Mark(const Root& root);
  // Opens a folder and reads what it is known by. The caller holds no lock: a
  // network share can take its time.
  static Root Opened(const std::wstring& path, const std::function<bool(HANDLE, FILE_ID_INFO&)>& wideIdOf);
  // Asks the root's handle where the folder is now. Called WITHOUT mutex_
  // held: a hung network share must stall only its own share's calls, never
  // the other shares' (the handle queries can take a network timeout).
  void Refresh(Root& root) const;
  // The root as refreshed just now (a copy); stores the result back.
  Root Refreshed(const std::string& share);
  Root RootOf(const std::string& share);
  void Remove(const std::string& share, const std::wstring& path, bool only_ask);
  void RequireCurrent(const std::string& share, const Root& root) const;
  std::atomic<bool> retired_{false};
  mutable std::mutex mutex_;
  std::map<std::string, Root> roots_;
  std::function<void()> beforeRename_;
  std::function<bool(HANDLE, FILE_ID_INFO&)> wideIdOf_;
  std::function<void()> parentPinned_;
  Away away_;
};

// Guarded by the channel's queue mutex. Bind at enqueue time, not when a
// worker finally runs. Only workers release the last directory handle.
class ShareBindings {
 public:
  using Ticket = std::weak_ptr<Files>;

  Ticket Bind(const std::string& id) const {
    const auto at = active_.find(id);
    return at == active_.end() ? Ticket{} : Ticket(at->second);
  }
  bool Current(const std::string& id, const Ticket& opening) const {
    const auto at = active_.find(id);
    return at != active_.end() && !opening.owner_before(at->second) && !at->second.owner_before(opening);
  }
  void Revoke(const std::string& id) {
    const auto at = active_.find(id);
    if (at == active_.end()) return;
    at->second->Retire();
    retired_.push_back(std::move(at->second));
    active_.erase(at);
  }
  Ticket BeginOpen(const std::string& id, bool room) {
    // A failed mode change must not leave the old writable share enabled.
    Revoke(id);
    if (!room) return {};
    auto owner = std::make_shared<Files>();
    active_.emplace(id, owner);
    return owner;
  }
  void FailedOpen(const std::string& id, const Ticket& opening) {
    if (Current(id, opening)) Revoke(id);
  }
  // The same folder opened again after its device was away (Files::Back).
  // What was asked of the opening before belongs to that one and ends with it,
  // so nothing sent before the loss reaches the folder now. False when the
  // share was closed or opened anew meanwhile.
  bool Replace(const std::string& id, const Ticket& opening, const std::shared_ptr<Files>& fresh) {
    if (!Current(id, opening)) return false;
    Revoke(id);
    active_.emplace(id, fresh);
    return true;
  }
  void RevokeAll() {
    while (!active_.empty()) Revoke(active_.begin()->first);
  }
  bool PendingRelease() const { return !retired_.empty(); }
  std::shared_ptr<Files> TakeRelease() {
    auto old = std::move(retired_.front());
    retired_.pop_front();
    return old;
  }

 private:
  std::map<std::string, std::shared_ptr<Files>> active_;
  std::deque<std::shared_ptr<Files>> retired_;
};

}  // namespace multitap::drive
