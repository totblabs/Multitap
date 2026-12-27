#pragma once
// WinFsp file system for one streaming drive share (docs/drive-redirection.md,
// "WinFsp backend"). Runs in the session user's helper process. Every callback
// becomes one or more drive-v1 operations on a `Backend` (the relay channel via
// the service); nothing here touches the VM's own files.
//
// The WinFsp DLL is never linked: `Api` is a table of the few exports used,
// resolved from the DLL FspLoad found, so a Host on a machine without WinFsp
// starts normally and the unit tests drive the callbacks with a fake table.
#include "drive_winfsp_wire.hpp"
#pragma warning(push, 0)
#include <winfsp/winfsp.h>
#pragma warning(pop)
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <list>
#include <sddl.h>
#include <shared_mutex>
#include <set>
#include <thread>
#include <tuple>

namespace host::drive::fs {
using Clock = std::chrono::steady_clock;

// ---- the WinFsp exports (names as in winfsp.h) -------------------------------
struct Api {
  NTSTATUS (*create)(PWSTR, const FSP_FSCTL_VOLUME_PARAMS*, const FSP_FILE_SYSTEM_INTERFACE*, FSP_FILE_SYSTEM**) = nullptr;
  VOID (*destroy)(FSP_FILE_SYSTEM*) = nullptr;
  NTSTATUS (*setMountPoint)(FSP_FILE_SYSTEM*, PWSTR) = nullptr;
  VOID (*removeMountPoint)(FSP_FILE_SYSTEM*) = nullptr;
  NTSTATUS (*startDispatcher)(FSP_FILE_SYSTEM*, ULONG) = nullptr;
  VOID (*stopDispatcher)(FSP_FILE_SYSTEM*) = nullptr;
  BOOLEAN (*acquireDirectoryBuffer)(PVOID*, BOOLEAN, PNTSTATUS) = nullptr;
  BOOLEAN (*fillDirectoryBuffer)(PVOID*, FSP_FSCTL_DIR_INFO*, PNTSTATUS) = nullptr;
  VOID (*releaseDirectoryBuffer)(PVOID*) = nullptr;
  VOID (*readDirectoryBuffer)(PVOID*, PWSTR, PVOID, ULONG, PULONG) = nullptr;
  VOID (*deleteDirectoryBuffer)(PVOID*) = nullptr;
  NTSTATUS (*version)(PUINT32) = nullptr;
  NTSTATUS (*notifyBegin)(FSP_FILE_SYSTEM*, ULONG) = nullptr;
  NTSTATUS (*notify)(FSP_FILE_SYSTEM*, FSP_FSCTL_NOTIFY_INFO*, SIZE_T) = nullptr;
  NTSTATUS (*notifyEnd)(FSP_FILE_SYSTEM*) = nullptr;
  bool notifies() const { return notifyBegin && notify && notifyEnd; }  // a drive works without them
  bool complete() const { return create && destroy && setMountPoint && removeMountPoint && startDispatcher && stopDispatcher && acquireDirectoryBuffer && fillDirectoryBuffer && releaseDirectoryBuffer && readDirectoryBuffer && deleteDirectoryBuffer; }
};
inline Api resolveApi(HMODULE module) {
  Api api;
  const auto symbol = [&](const char* name) { return module ? reinterpret_cast<void*>(GetProcAddress(module, name)) : nullptr; };
#define MULTITAP_FSP(field, name) api.field = reinterpret_cast<decltype(api.field)>(symbol(name))
  MULTITAP_FSP(create, "FspFileSystemCreate"); MULTITAP_FSP(destroy, "FspFileSystemDelete"); MULTITAP_FSP(setMountPoint, "FspFileSystemSetMountPoint");
  MULTITAP_FSP(removeMountPoint, "FspFileSystemRemoveMountPoint"); MULTITAP_FSP(startDispatcher, "FspFileSystemStartDispatcher"); MULTITAP_FSP(stopDispatcher, "FspFileSystemStopDispatcher");
  MULTITAP_FSP(acquireDirectoryBuffer, "FspFileSystemAcquireDirectoryBuffer"); MULTITAP_FSP(fillDirectoryBuffer, "FspFileSystemFillDirectoryBuffer");
  MULTITAP_FSP(releaseDirectoryBuffer, "FspFileSystemReleaseDirectoryBuffer"); MULTITAP_FSP(readDirectoryBuffer, "FspFileSystemReadDirectoryBuffer");
  MULTITAP_FSP(deleteDirectoryBuffer, "FspFileSystemDeleteDirectoryBuffer"); MULTITAP_FSP(version, "FspVersion");
  MULTITAP_FSP(notifyBegin, "FspFileSystemNotifyBegin"); MULTITAP_FSP(notify, "FspFileSystemNotify"); MULTITAP_FSP(notifyEnd, "FspFileSystemNotifyEnd");
#undef MULTITAP_FSP
  return api;
}

// ---- pure helpers ------------------------------------------------------------
inline constexpr uint64_t unixEpochFileTime = 116444736000000000ULL;
inline uint64_t toFileTime(int64_t ms) { return uint64_t(std::clamp<int64_t>(ms, 0, 253402300799999LL)) * 10000ULL + unixEpochFileTime; }
inline int64_t toUnixMs(uint64_t fileTime) { return fileTime < unixEpochFileTime ? 0 : int64_t(std::min<uint64_t>((fileTime - unixEpochFileTime) / 10000ULL, 253402300799999ULL)); }
inline int ticksOf(uint64_t fileTime) { return fileTime < unixEpochFileTime ? 0 : int((fileTime - unixEpochFileTime) % 10000ULL); }  // the 100 ns steps toUnixMs leaves out
inline int64_t nowMs() { FILETIME f; GetSystemTimeAsFileTime(&f); return toUnixMs((uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime); }
inline uint64_t indexNumber(const std::string& path) { uint64_t h = 1469598103934665603ULL; for (const unsigned char c : path) { h ^= c; h *= 1099511628211ULL; } return h ? h : 1; }
inline constexpr uint64_t allocationUnit = 4096;
inline uint64_t allocationFor(uint64_t size) { return (size + allocationUnit - 1) / allocationUnit * allocationUnit; }

// "\dir\file" (WinFsp) -> "dir/file" (drive-v1); "\" -> "". nullopt when the name is
// not a plain drive-v1 path (stream names, device names, trailing dots, too deep).
inline std::optional<std::string> toDrivePath(const wchar_t* name) {
  if (!name || name[0] != L'\\') return std::nullopt;
  std::wstring text(name + 1);
  while (!text.empty() && text.back() == L'\\') text.pop_back();
  if (text.empty()) return std::string();
  for (auto& c : text) if (c == L'\\') c = L'/';
  try {
    (void)pathSegments(text);
    return utf8(text);
  } catch (...) { return std::nullopt; }
}

// drive-v1 error -> NTSTATUS. `stale` is an operation on an already open handle:
// a vanished file or share there means the PC side went away.
inline NTSTATUS statusFor(const std::string& code, bool stale = false) {
  if (code.empty()) return STATUS_SUCCESS;
  if (code == "drive_not_found") return stale ? STATUS_FILE_INVALID : STATUS_OBJECT_NAME_NOT_FOUND;
  if (code == "drive_exists") return STATUS_OBJECT_NAME_COLLISION;
  if (code == "drive_not_empty") return STATUS_DIRECTORY_NOT_EMPTY;
  if (code == "drive_read_only") return STATUS_MEDIA_WRITE_PROTECTED;
  if (code == "drive_denied" || code == "drive_link_refused") return STATUS_ACCESS_DENIED;
  if (code == "drive_invalid_path") return STATUS_OBJECT_NAME_INVALID;
  if (code == "drive_share_unknown" || code == "drive_unavailable") return STATUS_NETWORK_NAME_DELETED;
  if (code == "drive_busy") return STATUS_SHARING_VIOLATION;
  if (code == "drive_no_space") return STATUS_DISK_FULL;
  if (code == "drive_is_directory") return STATUS_FILE_IS_A_DIRECTORY;
  if (code == "drive_not_directory") return STATUS_NOT_A_DIRECTORY;
  if (code == "drive_timeout") return STATUS_IO_TIMEOUT;
  return STATUS_UNEXPECTED_IO_ERROR;
}

struct Options {
  std::string shareId;                 // drive-v1 share id
  std::string token;                   // "Multitap-<43>": the UNC prefix \multitap\<token>
  std::wstring label;                  // "<name> (PC)"
  bool readOnly = false;
  std::wstring ownerSid;               // S-1-5-21-...: the only account (besides SYSTEM and Administrators) that may open the volume
  std::chrono::milliseconds callTimeout{70000};
  size_t blockBytes = chunkBytes;      // read cache block (= one drive-v1 read)
  size_t cacheBlocks = 48;             // 12 MiB per share
  size_t prefetchBlocks = maxInFlight; // read-ahead beyond a sequential read: up to the relay's 8 requests (2 MiB) in flight
  uint32_t fileInfoTimeoutMs = 1000;
  std::chrono::milliseconds lookEvery{2000};  // how often the PC is asked whether an open folder changed there
  ULONG dispatcherThreads = 8;
};

class ShareFs {
 public:
  ShareFs(const Api& api, Backend& backend, Options options) : api_(api), backend_(backend), options_(std::move(options)), readOnly_(options_.readOnly) {
    buildSecurity();
  }
  ShareFs(const ShareFs&) = delete; ShareFs& operator=(const ShareFs&) = delete;
  ~ShareFs() { unmount(); }

  // ---- lifecycle ----
  // Creates the volume, starts the dispatcher and takes the next free drive
  // letter (Z down). `letter` is "Z" on success. The mount belongs to the
  // calling process's logon session (DefineDosDevice without the launcher).
  NTSTATUS mount(std::wstring& letter) {
    if (fs_) return STATUS_INVALID_PARAMETER;
    if (!api_.complete() || sd_.empty()) return STATUS_NOT_SUPPORTED;
    if (!options_.blockBytes || options_.blockBytes > chunkBytes) return STATUS_INVALID_PARAMETER;
    ending_ = false;
    FSP_FSCTL_VOLUME_PARAMS params{};
    params.Version = sizeof(FSP_FSCTL_VOLUME_PARAMS);
    params.SectorSize = 4096; params.SectorsPerAllocationUnit = 1; params.MaxComponentLength = 255;
    FILETIME now; GetSystemTimeAsFileTime(&now); params.VolumeCreationTime = (uint64_t(now.dwHighDateTime) << 32) | now.dwLowDateTime;
    params.VolumeSerialNumber = uint32_t(indexNumber(options_.shareId + options_.token));
    params.IrpTimeout = 120000;                       // above the relay's 60 s request deadline: the PC side answers or the pair ends first
    params.FileInfoTimeout = options_.fileInfoTimeoutMs;
    params.VolumeInfoTimeoutValid = 1; params.VolumeInfoTimeout = 2000;
    params.DirInfoTimeoutValid = 1; params.DirInfoTimeout = options_.fileInfoTimeoutMs;
    params.SecurityTimeoutValid = 1; params.SecurityTimeout = 5000;
    params.CaseSensitiveSearch = 0; params.CasePreservedNames = 1; params.UnicodeOnDisk = 1; params.PersistentAcls = 1;
    params.UmFileContextIsUserContext2 = 1;            // each Open returns its own descriptor, not a shared file-node pointer
    params.ReparsePoints = 0; params.NamedStreams = 0; params.ExtendedAttributes = 0;
    params.ReadOnlyVolume = 0;                        // read-only is enforced per operation: the switch in the client changes it live
    params.FlushAndPurgeOnCleanup = 1;                // data is on the PC when the program closes the file
    const std::wstring prefix = L"\\multitap\\" + wide(options_.token);
    if (prefix.size() >= FSP_FSCTL_VOLUME_PREFIX_SIZE / sizeof(WCHAR)) return STATUS_INVALID_PARAMETER;
    wcscpy_s(params.Prefix, prefix.c_str()); wcscpy_s(params.FileSystemName, L"Multitap");
    FSP_FILE_SYSTEM* created = nullptr;
    NTSTATUS status = api_.create(const_cast<PWSTR>(L"" FSP_FSCTL_NET_DEVICE_NAME), &params, &interface_(), &created);
    if (!NT_SUCCESS(status)) return status;
    created->UserContext = this;
    fs_ = created;
    // Dispatcher first, then the mount point: shell notifications caused by the
    // new drive are answered instead of waiting for a dispatcher.
    status = api_.startDispatcher(fs_, options_.dispatcherThreads);
    if (NT_SUCCESS(status)) { dispatching_ = true; status = api_.setMountPoint(fs_, const_cast<PWSTR>(L"*:")); }
    if (!NT_SUCCESS(status)) { teardown(); return status; }
    letter = fs_->MountPoint && fs_->MountPoint[0] ? std::wstring(1, fs_->MountPoint[0]) : std::wstring();
    return STATUS_SUCCESS;
  }
  // Revocation / session end: the drive disappears first, in-flight callbacks
  // fail fast, then the dispatcher stops and the volume is deleted.
  void unmount() {
    revoked_ = true;
    teardown();
  }
  void setReadOnly(bool value) { readOnly_ = value; clearCaches(); }
  bool readOnly() const { return readOnly_; }
  const Options& options() const { return options_; }
  size_t cachedBlocks() { std::lock_guard lock(cacheMutex_); return blocks_.size(); }
  bool hasSecurity() const { return !sd_.empty(); }
  // Read only, called on the helper control thread while it owns this volume.
  std::wstring ownedVolumeName() const {
    if (!fs_ || !dispatching_ || revoked_) return {};
    const auto length = wcsnlen_s(fs_->VolumeName, std::size(fs_->VolumeName));
    return length && length < std::size(fs_->VolumeName) ? std::wstring(fs_->VolumeName, length) : std::wstring();
  }

  // ---- WinFsp callbacks (public for the tests; the trampolines call them) ----
  // A folder that programs here have open to list or to watch, and what Windows was told of it (lookOn).
  struct Known { Entry entry; bool sure = true; };  // sure: Windows was told this size and time and these marks
  using Names = std::map<std::wstring, Known>;      // by the name in capitals
  struct Own { unsigned underway = 0; bool crossed = false, written = false; };  // a name that is being changed from here (Mine, Wrote)
  struct Shown {
    std::string path; std::wstring spelled;  // spelled: as Windows calls it (File::spelled)
    size_t handles = 0; uint64_t order = 0;  // order: the newest is looked at first
    Names names; std::map<std::wstring, Own> own;
    int64_t time = 0;       // the folder's own time, from before `names` was listed
    bool listed = false;    // `names` holds what Windows knows
    bool whole = true;      // false: too long to be listed whole, so it cannot be compared
    bool again = false;     // to be listed at the next look, whatever its time says
    bool looked = false;    // a look is listing it
    bool worked = false;    // the desktop made, renamed or deleted something in it since the last look
    unsigned listings = 0;  // on their way, those of programs too
    unsigned away = 0, rest = 0, waited = 0;  // looks: since its last handle went, to be left out after a failure, put off while the desktop works in it
  };
  struct MutationGate {
    std::timed_mutex mutex;
    std::atomic<bool> protect{false};  // READONLY is wanted, and is given to the PC when no handle here can write to the file any more
  };
  struct File {
    std::string path; bool dir = false, dirty = false, deleteOnClose = false, invalid = false;
    bool writes = false;  // may change what the file holds, until its cleanup
    std::wstring spelled;  // the name as it is on the PC, for Windows (trueNames_)
    FSP_FSCTL_FILE_INFO info{}; PVOID dirBuffer = nullptr; uint64_t lastEnd = ~0ULL; unsigned streak = 0;
    int64_t fetchedSize = -1, fetchedModified = -1;  // identity the read cache is keyed with (the time in 100 ns: stamp)
    Clock::time_point metadataAt = Clock::now(); uint64_t mutation = 0;
    bool known = true;  // false: a change failed on its way, and only the PC can say what the file holds now (doubt)
    // Shared by case-insensitive aliases of this path in this share. Lifetime
    // follows open descriptors, so the coordination table cannot grow per name.
    std::shared_ptr<MutationGate> mutationGate = std::make_shared<MutationGate>();
    std::atomic<bool> agreed{false};  // the PC said that it would delete this (canDelete)
    std::shared_ptr<Shown> shown;     // of a folder that is open to be listed or watched (enter)
    std::mutex mutex;
  };

  NTSTATUS getVolumeInfo(FSP_FSCTL_VOLUME_INFO* info) {
    if (revoked_) return STATUS_NETWORK_NAME_DELETED;
    uint64_t total = 1ULL << 40, free = 1ULL << 40;   // unknown space must not look full
    const Result root = call(statCall(""));
    if (root.ok() && root.entry.hasSpace) { total = root.entry.total; free = root.entry.free; }
    else if (!root.ok() && root.error != "drive_unavailable") return statusFor(root.error);
    *info = FSP_FSCTL_VOLUME_INFO{}; info->TotalSize = total; info->FreeSize = free;
    const size_t chars = std::min<size_t>(options_.label.size(), 31);
    wmemcpy(info->VolumeLabel, options_.label.c_str(), chars); info->VolumeLabelLength = UINT16(chars * sizeof(WCHAR));
    return STATUS_SUCCESS;
  }
  NTSTATUS getSecurityByName(PWSTR name, PUINT32 attributes, PSECURITY_DESCRIPTOR descriptor, SIZE_T* descriptorSize) {
    if (revoked_) return STATUS_NETWORK_NAME_DELETED;
    const auto path = toDrivePath(name); if (!path) return STATUS_OBJECT_NAME_INVALID;
    const Result found = stat(*path);
    if (!found.ok()) return found.error == "drive_not_directory" ? STATUS_OBJECT_PATH_NOT_FOUND : statusFor(found.error);
    if (attributes) *attributes = attributesOf(found.entry);
    return copySecurity(descriptor, descriptorSize);
  }
  NTSTATUS open(PWSTR name, UINT32 createOptions, UINT32 granted, PVOID* context, FSP_FSCTL_FILE_INFO* info) {
    std::shared_lock namespaceLock(namespaceMutex_);
    if (revoked_) return STATUS_NETWORK_NAME_DELETED;
    const auto path = toDrivePath(name); if (!path) return STATUS_OBJECT_NAME_INVALID;
    Result found = stat(*path);
    if (!found.ok()) return statusFor(found.error);
    if ((createOptions & FILE_DIRECTORY_FILE) && !found.entry.dir) return STATUS_NOT_A_DIRECTORY;
    if ((createOptions & FILE_NON_DIRECTORY_FILE) && found.entry.dir) return STATUS_FILE_IS_A_DIRECTORY;
    const bool writes = !found.entry.dir && (granted & (FILE_WRITE_DATA | FILE_APPEND_DATA));
    // Whether another program has the file open is told here on a local disk, where a program looks for it (Office then offers to
    // open it read-only), and not at its first save. Only the PC knows, and only at this moment.
    if (writes && !readOnly_) {
      Result now = writable(*path);
      if (now.ok()) found = std::move(now); else if (now.error != "drive_unsupported") return statusFor(now.error);  // an older app cannot say
    }
    auto file = std::make_unique<File>(); file->path = *path; file->dir = found.entry.dir; file->writes = writes;
    fill(found.entry, *path, file->info); file->fetchedSize = int64_t(found.entry.size); file->fetchedModified = stamp(found.entry);
    file->spelled = spell(*path, found.entry.name, found.entry.dir);
    File* const opened = file.get(); remember(std::move(file), context, info);
    if (opened->dir && (granted & FILE_LIST_DIRECTORY)) enter(opened);
    return STATUS_SUCCESS;
  }
  NTSTATUS create(PWSTR name, UINT32 createOptions, UINT32 granted, UINT32 attributes, PSECURITY_DESCRIPTOR, UINT64, PVOID* context, FSP_FSCTL_FILE_INFO* info) {
    std::shared_lock namespaceLock(namespaceMutex_);
    if (revoked_) return STATUS_NETWORK_NAME_DELETED;
    if (readOnly_) return STATUS_MEDIA_WRITE_PROTECTED;
    const auto path = toDrivePath(name); if (!path || path->empty()) return STATUS_OBJECT_NAME_INVALID;
    const bool dir = (createOptions & FILE_DIRECTORY_FILE) != 0, writes = !dir && (granted & (FILE_WRITE_DATA | FILE_APPEND_DATA));
    // The marks the program makes it with. ARCHIVE every new file has, so only the others are said. READONLY waits where this very
    // handle is going to write: on a local disk it may, and the PC opens the file anew for each write.
    const int64_t wanted = attributes & (dir ? folderGiven : fileMarks & ~FILE_ATTRIBUTE_ARCHIVE), now = wanted & ~(writes ? FILE_ATTRIBUTE_READONLY : 0);
    Mine mine(*this, *path);
    Call c; c.op = Op::create; c.share = options_.shareId; c.path = *path; c.dir = dir; c.truncate = false; if (now) c.attributes = now | (dir ? 0 : FILE_ATTRIBUTE_ARCHIVE);
    Result made = call(c);
    const bool plain = made.error == "drive_unsupported"; if (plain) { c.attributes = -1; made = call(std::move(c)); }  // an older app
    clearStats();
    if (!made.ok()) return made.error == "drive_not_found" ? STATUS_OBJECT_PATH_NOT_FOUND : statusFor(made.error);
    auto file = std::make_unique<File>(); file->path = *path; file->dir = dir; file->writes = writes; file->mutationGate->protect = wanted != now && !plain;
    Entry entry; entry.name = path->substr(path->rfind('/') == std::string::npos ? 0 : path->rfind('/') + 1); entry.dir = dir; entry.modified = entry.created = nowMs();
    if (now && !plain) entry.attributes = now | (dir ? 0 : FILE_ATTRIBUTE_ARCHIVE);
    fill(entry, *path, file->info); file->fetchedSize = 0; file->fetchedModified = stamp(entry); mine.is(entry);
    file->spelled = spell(*path, entry.name, dir);
    File* const opened = file.get(); remember(std::move(file), context, info);
    if (dir && (granted & FILE_LIST_DIRECTORY)) enter(opened);
    return STATUS_SUCCESS;
  }
  NTSTATUS overwrite(File* file, UINT32 attributes, BOOLEAN replace, UINT64, FSP_FSCTL_FILE_INFO* info) {
    std::shared_lock namespaceLock(namespaceMutex_);
    if (revoked_) return STATUS_NETWORK_NAME_DELETED;
    if (file->invalid) return STATUS_FILE_DELETED;
    if (readOnly_) return STATUS_MEDIA_WRITE_PROTECTED;
    if (file->dir) return STATUS_FILE_IS_A_DIRECTORY;
    std::unique_lock mutationLock(file->mutationGate->mutex, std::defer_lock);
    if (!mutationLock.try_lock_for(options_.callTimeout)) return STATUS_IO_TIMEOUT;
    NTSTATUS status = setSizeLocked(file, 0);
    // The marks it is written anew with come to those it has, or (superseded) take their place. ARCHIVE the PC sets itself.
    UINT32 own; { std::lock_guard lock(file->mutex); own = file->info.FileAttributes & UINT32(fileMarks); }
    const UINT32 wanted = (attributes & UINT32(fileMarks)) | (replace ? 0 : own) | FILE_ATTRIBUTE_ARCHIVE;
    if (NT_SUCCESS(status) && wanted != (own | FILE_ATTRIBUTE_ARCHIVE)) status = give(file, wanted, 0, 0);
    if (!NT_SUCCESS(status)) return status;
    std::lock_guard lock(file->mutex); *info = file->info; return STATUS_SUCCESS;
  }
  VOID cleanup(File* file, PWSTR, ULONG flags) {
    std::shared_lock namespaceLock(namespaceMutex_);
    if (file) leave(file);
    if (!file || revoked_ || file->invalid) return;
    { std::lock_guard lock(file->mutex); file->writes = false; }
    if (flags & FspCleanupDelete) {
      if (readOnly_) return;
      Mine mine(*this, file->path); mine.is(std::nullopt);  // for Windows it is gone, whatever the PC answers
      Call c; c.op = Op::remove; c.share = options_.shareId; c.path = file->path;
      // Nobody hears this answer. Where the PC has agreed to the deletion the program goes on without it, so that being asked first
      // costs a deletion of many files no time. What has to do with the name waits for it (settled).
      if (file->agreed) removeBehind(std::move(c)); else (void)call(std::move(c));
      clearCaches(); forgetNames(file->path);
    } else if (file->mutationGate->protect && !readOnly_ && !writing(file) && file->mutationGate->protect.exchange(false)) {
      // Made read-only while it was still written, and nobody here can write to it any more.
      const Wrote own(*this, file->path); Call c; c.op = Op::touch; c.share = options_.shareId; c.path = file->path;
      { std::lock_guard lock(file->mutex); c.attributes = (file->info.FileAttributes & fileMarks) | FILE_ATTRIBUTE_READONLY; }
      (void)call(std::move(c)); clearStats();
    }
    // Every write was answered by the PC before the program heard of it, so a
    // closed file is whole there. As on a local disk, only a program that asks
    // (FlushFileBuffers) waits for the PC's disk: waiting at every close took
    // most of the time of a small file.
  }
  VOID close(File* file) {
    if (!file) return;
    leave(file);
    std::lock_guard lock(filesMutex_); files_.erase(file);
    if (file->dirBuffer) api_.deleteDirectoryBuffer(&file->dirBuffer);
    delete file;
  }
  NTSTATUS read(File* file, PVOID buffer, UINT64 offset, ULONG length, PULONG transferred) {
    std::shared_lock namespaceLock(namespaceMutex_);
    *transferred = 0;
    if (revoked_) return STATUS_NETWORK_NAME_DELETED;
    if (file->invalid) return STATUS_FILE_DELETED;
    if (file->dir) return STATUS_FILE_IS_A_DIRECTORY;
    if (!length) return STATUS_SUCCESS;
    if (offset > wire::maxFileSize) return STATUS_INVALID_PARAMETER;
    bool expired; { std::lock_guard lock(file->mutex); expired = Clock::now() - file->metadataAt >= std::chrono::milliseconds(options_.fileInfoTimeoutMs); }
    if (expired) { const NTSTATUS status = refreshFile(file); if (!NT_SUCCESS(status)) return status; }
    uint64_t size; int64_t modified; bool sequential;
    { std::lock_guard lock(file->mutex); size = file->info.FileSize; modified = file->fetchedModified; sequential = offset == file->lastEnd; file->streak = sequential ? file->streak + 1 : 0; }
    if (offset >= size) return STATUS_END_OF_FILE;
    const uint64_t want = std::min<uint64_t>(length, size - offset), last = offset + want - 1, block = options_.blockBytes;
    // Bound retained futures/data even if an application requests a very large
    // read. At most one relay window is dispatched ahead of the copied bytes.
    uint64_t done = 0, next = offset / block; bool eof = false;
    while (next <= last / block && !eof) {
      const uint64_t first = next;
      std::vector<std::shared_future<Result>> parts;
      while (next <= last / block && parts.size() < maxInFlight) parts.push_back(blockFuture(file->path, next++, size, modified));
      for (size_t i = 0; i < parts.size(); ++i) {
        const Result& part = wait(parts[i]);
        if (!part.ok()) { dropBlock(file->path, first + i, size, modified); return statusFor(part.error, true); }
        const uint64_t blockStart = (first + i) * block, from = std::max<uint64_t>(offset + done, blockStart) - blockStart;
        if (from >= part.data.size()) { eof = true; break; }
        const uint64_t take = std::min<uint64_t>(part.data.size() - from, want - done);
        memcpy(static_cast<uint8_t*>(buffer) + done, part.data.data() + from, size_t(take)); done += take;
        if (part.data.size() < block) { eof = true; break; }
      }
    }
    // Read-ahead only after a sequential pattern; random reads never pay for it. It grows with the run of sequential reads
    // (2, 4, then prefetchBlocks blocks ahead), so a short sequential burst costs little and a copy keeps the relay's window full.
    unsigned streak; { std::lock_guard lock(file->mutex); streak = file->streak; }
    const size_t ahead = std::min<size_t>(options_.prefetchBlocks, size_t(1) << std::min(streak, 3u));
    if (!eof && streak >= 1) for (size_t i = 1; i <= ahead; ++i) { const uint64_t b = last / block + i; if (b * block < size) (void)blockFuture(file->path, b, size, modified); }
    { std::lock_guard lock(file->mutex); file->lastEnd = offset + done; }
    *transferred = ULONG(done);
    return done ? STATUS_SUCCESS : STATUS_END_OF_FILE;
  }
  NTSTATUS write(File* file, PVOID buffer, UINT64 offset, ULONG length, BOOLEAN toEnd, BOOLEAN constrained, PULONG transferred, FSP_FSCTL_FILE_INFO* info) {
    std::shared_lock namespaceLock(namespaceMutex_);
    *transferred = 0;
    if (revoked_) return STATUS_NETWORK_NAME_DELETED;
    if (file->invalid) return STATUS_FILE_DELETED;
    if (readOnly_) return STATUS_MEDIA_WRITE_PROTECTED;
    if (file->dir) return STATUS_FILE_IS_A_DIRECTORY;
    // Serialize successful local writes/size changes, including fresh EOF lookup
    // through observed replies (a timeout does not prove backend cancellation).
    // The eight chunks within a write still run together;
    // unrelated files and all reads do not acquire this gate.
    std::unique_lock mutationLock(file->mutationGate->mutex, std::defer_lock);
    if (!mutationLock.try_lock_for(options_.callTimeout)) return STATUS_IO_TIMEOUT;
    if (revoked_) return STATUS_NETWORK_NAME_DELETED;
    if (readOnly_) return STATUS_MEDIA_WRITE_PROTECTED;
    bool known; { std::lock_guard lock(file->mutex); known = file->known; }
    if (toEnd || constrained || !known) { const NTSTATUS status = refreshFile(file, true); if (!NT_SUCCESS(status)) return status; }
    uint64_t size; { std::lock_guard lock(file->mutex); size = file->info.FileSize; }
    if (toEnd) offset = size;
    if (constrained) { if (offset >= size) { std::lock_guard lock(file->mutex); *info = file->info; return STATUS_SUCCESS; } length = ULONG(std::min<uint64_t>(length, size - offset)); }
    if (offset > wire::maxFileSize || uint64_t(length) > wire::maxFileSize - offset) return STATUS_INVALID_PARAMETER;
    if (!length) { std::lock_guard lock(file->mutex); *info = file->info; return STATUS_SUCCESS; }
    // Chunks go out together (the relay carries 8), answers are checked in order.
    const Wrote own(*this, file->path);
    std::vector<std::future<Result>> sent; NTSTATUS failure = STATUS_SUCCESS; bool reached = false;
    const auto settle = [&](size_t until) {
      for (size_t i = 0; i < until && i < sent.size(); ++i) {
        const Result r = wait(sent[i]);
        if (r.ok()) reached = true; else if (NT_SUCCESS(failure)) failure = statusFor(r.error, true);
      }
    };
    for (uint64_t at = 0; at < length && NT_SUCCESS(failure);) {
      const size_t n = size_t(std::min<uint64_t>(chunkBytes, length - at));
      Call c; c.op = Op::write; c.share = options_.shareId; c.path = file->path; c.offset = offset + at; c.truncate = false;
      c.data.assign(static_cast<const uint8_t*>(buffer) + at, static_cast<const uint8_t*>(buffer) + at + n);
      at += n; sent.push_back(submit(std::move(c)));
      if (sent.size() >= maxInFlight) { settle(1); sent.erase(sent.begin()); }
    }
    settle(sent.size());
    invalidatePath(file->path);
    // A smaller count would tell the program that all went well: most look at the result only, and few come back with the rest. As
    // on a local disk, a write that failed anywhere has failed, though its other parts may be on the PC.
    if (!NT_SUCCESS(failure)) { doubt(file, reached); return failure; }
    *transferred = length;
    {
      std::lock_guard lock(file->mutex);
      if (offset + length > file->info.FileSize) { file->info.FileSize = offset + length; file->info.AllocationSize = allocationFor(file->info.FileSize); }
      file->info.LastWriteTime = file->info.ChangeTime = toFileTime(nowMs()); file->dirty = true; file->fetchedSize = -1; file->metadataAt = Clock::now(); ++file->mutation;
      *info = file->info;
    }
    propagateInfo(file);
    return STATUS_SUCCESS;
  }
  NTSTATUS flush(File* file, FSP_FSCTL_FILE_INFO* info) {
    std::shared_lock namespaceLock(namespaceMutex_);
    if (revoked_) return STATUS_NETWORK_NAME_DELETED;
    if (!file) {
      std::map<std::string, uint64_t> dirty;
      { std::lock_guard filesLock(filesMutex_); for (auto* open : files_) { std::lock_guard lock(open->mutex); if (open->dirty && !open->dir && !open->invalid) dirty[open->path] = open->mutation; } }
      for (const auto& [path, mutation] : dirty) {
        Call c; c.op = Op::flush; c.share = options_.shareId; c.path = path;
        const Result r = call(std::move(c)); if (!r.ok()) return statusFor(r.error, true);
        std::lock_guard filesLock(filesMutex_); for (auto* open : files_) { std::lock_guard lock(open->mutex); if (open->path == path && open->mutation == mutation) open->dirty = false; }
      }
      return STATUS_SUCCESS;
    }
    if (file->invalid) return STATUS_FILE_DELETED;
    if (!file->dir) {
      uint64_t mutation; { std::lock_guard lock(file->mutex); mutation = file->mutation; }
      Call c; c.op = Op::flush; c.share = options_.shareId; c.path = file->path;
      const Result r = call(std::move(c)); if (!r.ok()) return statusFor(r.error, true);
      // A later write may have finished while this flush was in flight. Its
      // dirty state belongs to a newer mutation and still needs a flush.
      std::lock_guard lock(file->mutex); if (file->mutation == mutation) file->dirty = false;
    }
    return told(file, info);
  }
  NTSTATUS getFileInfo(File* file, FSP_FSCTL_FILE_INFO* info) {
    std::shared_lock namespaceLock(namespaceMutex_);
    if (revoked_) return STATUS_NETWORK_NAME_DELETED;
    if (file->invalid) return STATUS_FILE_DELETED;
    const NTSTATUS status = refreshFile(file); if (!NT_SUCCESS(status)) return status;
    std::lock_guard lock(file->mutex); *info = file->info; return STATUS_SUCCESS;
  }
  // The time of the last access nobody keeps on the PC, nor the one of the last change.
  NTSTATUS setBasicInfo(File* file, UINT32 attributes, UINT64 created, UINT64, UINT64 written, UINT64, FSP_FSCTL_FILE_INFO* info) {
    std::shared_lock namespaceLock(namespaceMutex_);
    if (revoked_) return STATUS_NETWORK_NAME_DELETED;
    if (file->invalid) return STATUS_FILE_DELETED;
    const NTSTATUS status = give(file, attributes, created, written); if (!NT_SUCCESS(status)) return status;
    return told(file, info);
  }
  NTSTATUS setFileSize(File* file, UINT64 newSize, BOOLEAN allocationOnly, FSP_FSCTL_FILE_INFO* info) {
    std::shared_lock namespaceLock(namespaceMutex_);
    if (revoked_) return STATUS_NETWORK_NAME_DELETED;
    if (file->invalid) return STATUS_FILE_DELETED;
    if (readOnly_) return STATUS_MEDIA_WRITE_PROTECTED;
    if (file->dir) return STATUS_FILE_IS_A_DIRECTORY;
    if (newSize > wire::maxFileSize) return STATUS_INVALID_PARAMETER;
    std::unique_lock mutationLock(file->mutationGate->mutex, std::defer_lock);
    if (!mutationLock.try_lock_for(options_.callTimeout)) return STATUS_IO_TIMEOUT;
    if (revoked_) return STATUS_NETWORK_NAME_DELETED;
    if (readOnly_) return STATUS_MEDIA_WRITE_PROTECTED;
    // An allocation size is only a promise; it shortens the file when smaller (WinFsp contract), never extends it.
    if (allocationOnly) {
      FSP_FSCTL_FILE_INFO now; const NTSTATUS status = told(file, &now); if (!NT_SUCCESS(status)) return status;
      if (newSize >= now.FileSize) { std::lock_guard lock(file->mutex); file->info.AllocationSize = std::max(allocationFor(newSize), file->info.AllocationSize); *info = file->info; return STATUS_SUCCESS; }
    }
    const NTSTATUS status = setSizeLocked(file, newSize);
    if (!NT_SUCCESS(status)) return status;
    std::lock_guard lock(file->mutex); *info = file->info; return STATUS_SUCCESS;
  }
  // A program is told here whether its deletion works, and nowhere else: Cleanup, which deletes, has no answer to give. So the PC is
  // asked now, where a program may have the file open. What is gone there already is deleted.
  NTSTATUS canDelete(File* file, PWSTR) {
    std::shared_lock namespaceLock(namespaceMutex_);
    if (revoked_) return STATUS_NETWORK_NAME_DELETED;
    if (file->invalid) return STATUS_FILE_DELETED;
    if (readOnly_) return STATUS_MEDIA_WRITE_PROTECTED;
    if (file->path.empty()) return STATUS_ACCESS_DENIED;
    Call ask; ask.op = Op::deletable; ask.share = options_.shareId; ask.path = file->path;
    const Result answer = call(std::move(ask)); file->agreed = answer.ok();
    if (answer.error != "drive_unsupported") return answer.error == "drive_not_found" ? STATUS_SUCCESS : statusFor(answer.error, true);
    // An older app cannot say: only a folder's listing tells whether it is empty.
    if (!file->dir) return STATUS_SUCCESS;
    Call c; c.op = Op::list; c.share = options_.shareId; c.path = file->path; c.cursor = 0;
    const Result r = call(std::move(c)); if (!r.ok()) return statusFor(r.error, true);
    return r.entries.empty() && !r.next ? STATUS_SUCCESS : STATUS_DIRECTORY_NOT_EMPTY;
  }
  NTSTATUS setDelete(File* file, PWSTR name, BOOLEAN remove) { return remove ? canDelete(file, name) : STATUS_SUCCESS; }
  NTSTATUS rename(File* file, PWSTR from, PWSTR to, BOOLEAN replace) {
    std::unique_lock namespaceLock(namespaceMutex_);
    if (revoked_) return STATUS_NETWORK_NAME_DELETED;
    if (file->invalid) return STATUS_FILE_DELETED;
    if (readOnly_) return STATUS_MEDIA_WRITE_PROTECTED;
    const auto source = toDrivePath(from), target = toDrivePath(to);
    if (!source || !target || source->empty() || target->empty()) return STATUS_OBJECT_NAME_INVALID;
    Mine there(*this, *target), here(*this, *source);  // the old name goes first, also where only its letters change
    Call c; c.op = Op::rename; c.share = options_.shareId; c.path = *source; c.to = *target; c.replace = replace != FALSE;
    const Result r = call(std::move(c)); clearCaches(); forgetNames(*source); forgetNames(*target);
    if (!r.ok()) return r.error == "drive_not_found" ? STATUS_OBJECT_NAME_NOT_FOUND : statusFor(r.error);
    Entry now; now.name = target->substr(target->rfind('/') == std::string::npos ? 0 : target->rfind('/') + 1); now.dir = file->dir;
    here.is(std::nullopt); there.is(now);
    if (file->dir) { (void)spell(*target, now.name, true); renameShown(*source, *target); }
    // Every open descriptor under a renamed directory follows the new path.
    // An overwritten destination descriptor must never rebind to the new file.
    std::lock_guard filesLock(filesMutex_);
    for (auto* open : files_) {
      std::lock_guard lock(open->mutex);
      const auto moved = remapPath(open->path, *source, *target);
      if (moved) { open->path = *moved; open->metadataAt = Clock::time_point{}; }
      else if (replace && remapPath(open->path, *target, *target)) open->invalid = true;
    }
    return STATUS_SUCCESS;
  }
  NTSTATUS getSecurity(File*, PSECURITY_DESCRIPTOR descriptor, SIZE_T* size) { return copySecurity(descriptor, size); }
  NTSTATUS setSecurity(File*, SECURITY_INFORMATION, PSECURITY_DESCRIPTOR) { return STATUS_SUCCESS; }  // ACLs are not stored on the PC (like RDP's drives)
  NTSTATUS readDirectory(File* file, PWSTR, PWSTR marker, PVOID buffer, ULONG length, PULONG transferred) {
    std::shared_lock namespaceLock(namespaceMutex_);
    *transferred = 0;
    if (revoked_) return STATUS_NETWORK_NAME_DELETED;
    if (file->invalid) return STATUS_FILE_DELETED;
    if (!file->dir) return STATUS_NOT_A_DIRECTORY;
    NTSTATUS status = STATUS_SUCCESS;
    if (api_.acquireDirectoryBuffer(&file->dirBuffer, marker == nullptr, &status)) {
      std::vector<Entry> all; NTSTATUS failure = STATUS_SUCCESS;
      if (!listed(file->path, all)) {
        Reading reading(*this, file);  // may have waited for a look that listed it
        if (!listed(file->path, all)) {
          const uint64_t generation = cacheGeneration(); bool whole = false;
          const Result last = pages(file->path, all, whole, [this](Call c) { return call(std::move(c)); });
          if (last.ok()) { rememberListing(file->path, all, generation); reading.got(all, whole); } else failure = statusFor(last.error, true);
        }
      }
      if (NT_SUCCESS(failure)) {
        Entry self; self.dir = true; self.modified = self.created = nowMs();
        if (!file->path.empty()) {
          std::vector<std::pair<std::wstring, Entry>> rows{{L".", self}, {L"..", self}};
          for (const auto& e : all) try { rows.emplace_back(wide(e.name), e); } catch (...) {}
          for (const auto& [name, e] : rows) if (!addEntry(file, name, e, &status)) break;
        } else for (const auto& e : all) { try { if (!addEntry(file, wide(e.name), e, &status)) break; } catch (...) {} }
      } else status = failure;
      api_.releaseDirectoryBuffer(&file->dirBuffer);
    }
    if (!NT_SUCCESS(status)) return status;
    api_.readDirectoryBuffer(&file->dirBuffer, marker, buffer, length, transferred);
    return STATUS_SUCCESS;
  }

  // ---- test observation ----
  std::atomic<size_t> statCalls{0};  // backend stat calls (the lookup cache's effect)
 private:
  const Api& api_; Backend& backend_; Options options_;
  std::atomic<bool> readOnly_{false}, revoked_{false};
  FSP_FILE_SYSTEM* fs_ = nullptr; bool dispatching_ = false;
  std::vector<BYTE> sd_;
  std::shared_mutex namespaceMutex_;
  std::mutex filesMutex_; std::set<File*> files_;

  void remember(std::unique_ptr<File> file, PVOID* context, FSP_FSCTL_FILE_INFO* info) {
    std::lock_guard lock(filesMutex_);
    for (auto* open : files_) if (!open->invalid && samePath(open->path, file->path)) { file->mutationGate = open->mutationGate; break; }
    protecting(file.get()); *info = file->info; *context = file.get(); files_.insert(file.release());
  }
  // Whether a handle to this file can still write to it.
  bool writing(const File* file) {
    std::lock_guard filesLock(filesMutex_);
    return std::any_of(files_.begin(), files_.end(), [&](File* open) { if (open->invalid || open->mutationGate != file->mutationGate) return false; std::lock_guard lock(open->mutex); return open->writes; });
  }
  // A mark that waits is shown already, as it would be on a local disk.
  static void protecting(File* file) { if (file->mutationGate->protect) file->info.FileAttributes = (file->info.FileAttributes & ~UINT32(FILE_ATTRIBUTE_NORMAL)) | FILE_ATTRIBUTE_READONLY; }
  // What a program sets beside the contents goes to the PC in one request. What it leaves alone, and a mark that is so already, is
  // not sent. Of a folder only HIDDEN is given; its times stay the PC's.
  NTSTATUS give(File* file, UINT32 attributes, UINT64 created, UINT64 written) {
    // The drive's top is the folder that is shared, and keeps what it has: robocopy gives a target the marks of its source.
    if (file->path.empty()) return STATUS_SUCCESS;
    const auto meant = [&](UINT64 time) { return !file->dir && time && time < ~0ULL - 1; };  // 0, -1 and -2 name no time
    Call c; c.op = Op::touch; c.share = options_.shareId; c.path = file->path; bool later = false;
    if (meant(written)) { c.modified = toUnixMs(written); c.modifiedTicks = ticksOf(written); }
    if (meant(created)) { c.created = toUnixMs(created); c.createdTicks = ticksOf(created); }
    if (attributes != INVALID_FILE_ATTRIBUTES) {
      const UINT32 given = UINT32(file->dir ? folderGiven : fileMarks); UINT32 wanted = attributes & given, has; bool sure;
      { std::lock_guard lock(file->mutex); has = file->info.FileAttributes & given; sure = file->known && Clock::now() - file->metadataAt < std::chrono::milliseconds(options_.fileInfoTimeoutMs); }
      if (sure && wanted == has) attributes = INVALID_FILE_ATTRIBUTES;
      // The PC opens the file anew for each write, so a mark that forbids writing waits for the handles here that may still do it.
      else if ((wanted & FILE_ATTRIBUTE_READONLY) && writing(file)) { later = true; wanted &= ~UINT32(FILE_ATTRIBUTE_READONLY); if (!sure || wanted != has) c.attributes = wanted; }
      else c.attributes = wanted;
    }
    const bool now = c.modified >= 0 || c.created >= 0 || c.attributes >= 0;
    if (!now && !later) return STATUS_SUCCESS;
    if (readOnly_) return STATUS_MEDIA_WRITE_PROTECTED;
    const Wrote own(*this, file->path); Result r; bool older = false;
    if (now) {
      r = call(c); older = r.error == "drive_unsupported";
      // An older app keeps the last write time, to the millisecond, and nothing else.
      if (older && c.modified < 0) return STATUS_SUCCESS;
      if (older) { c.created = c.attributes = -1; c.modifiedTicks = 0; r = call(std::move(c)); }
      if (!r.ok()) return statusFor(r.error, true);
      clearStats();
    }
    if (attributes != INVALID_FILE_ATTRIBUTES && !older) file->mutationGate->protect = later;
    { std::lock_guard lock(file->mutex);
      if (!r.entry.name.empty()) describe(r.entry, file->info);
      else if (meant(written)) file->info.LastWriteTime = file->info.ChangeTime = written;
      protecting(file); }
    propagateInfo(file); return STATUS_SUCCESS;
  }
  static bool samePath(const std::string& a, const std::string& b) {
    const auto first = wide(a), second = wide(b);
    return first.size() == second.size() && CompareStringOrdinal(first.data(), int(first.size()), second.data(), int(second.size()), TRUE) == CSTR_EQUAL;
  }
  // How the names on the PC are spelled. Windows takes a name in any letters and asks the file system which ones are right;
  // without an answer it takes capitals only: programs that ask for a file's path then read Z:\DOCS\REPORT.TXT, and changing
  // nothing but a name's letters does nothing, because the file seems to have the new name already.
  // Windows compares these names letter by letter when it tells a folder's window what changed in it. A folder therefore has
  // one spelling, the PC's, for as long as something in it is open: each one on the way is asked for once and remembered.
  std::mutex namesMutex_; std::map<std::wstring, std::wstring> trueNames_;  // folder in capitals -> as it is on the PC
  static constexpr size_t maxTrueNames = 4096;
  static std::wstring capitals(std::wstring text) { if (!text.empty()) (void)LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, text.data(), int(text.size()), text.data(), int(text.size()), nullptr, nullptr, 0); return text; }
  std::wstring spell(const std::string& path, const std::string& real, bool dir) {
    try {
      std::wstring out; bool sure = true;
      for (size_t from = 0; !path.empty() && from != std::string::npos;) {
        const size_t end = path.find('/', from); const bool last = end == std::string::npos;
        const auto way = path.substr(0, end), part = path.substr(from, last ? end : end - from);
        from = last ? end : end + 1;
        std::string name = real;
        if (!last) {
          { std::lock_guard lock(namesMutex_); const auto known = trueNames_.find(capitals(wide(way))); if (known != trueNames_.end()) { out = known->second; continue; } }
          const Result found = stat(way); name = found.entry.name; sure = sure && found.ok() && found.entry.dir;
        }
        // The answer may differ in its letters only (not a short 8.3 name's long one).
        if (!out.empty()) out += L'/';
        out += wide(samePath(part, name) ? name : part);
        if (sure && (!last || dir)) out = rememberName(way, out);
      }
      return out;
    } catch (...) { return {}; }
  }
  // The letters that count from now on: the known ones while somebody has the folder, or something in it, open by them.
  std::wstring rememberName(const std::string& way, const std::wstring& name) {
    std::wstring before;
    { std::lock_guard lock(namesMutex_); const auto known = trueNames_.find(capitals(name)); if (known != trueNames_.end()) before = known->second; }
    if (!before.empty() && before != name) {
      { std::lock_guard lock(filesMutex_); for (const auto* open : files_) if (!open->invalid && remapPath(open->path, way, way)) return before; }
      forgetNames(way);
    }
    std::lock_guard lock(namesMutex_);
    if (trueNames_.size() >= maxTrueNames) trueNames_.clear();
    trueNames_[capitals(name)] = name; return name;
  }
  void forgetNames(const std::string& path) {
    try {
      const auto gone = capitals(wide(path)); std::lock_guard lock(namesMutex_);
      for (auto it = trueNames_.lower_bound(gone); it != trueNames_.end() && it->first.compare(0, gone.size(), gone) == 0;) if (it->first.size() == gone.size() || it->first[gone.size()] == L'/') it = trueNames_.erase(it); else ++it;
    } catch (...) { }
  }
  // Tells Windows (Create and Open only: their `info` is the larger FSP_FSCTL_OPEN_FILE_INFO).
  static NTSTATUS named(NTSTATUS status, PVOID* context, FSP_FSCTL_FILE_INFO* info) {
    const File* opened = status == STATUS_SUCCESS ? file(*context) : nullptr;
    if (!opened || opened->spelled.empty()) return status;
    auto* out = FspFileSystemGetOpenFileInfo(info); const size_t size = (opened->spelled.size() + 1) * sizeof(WCHAR);
    if (!out->NormalizedName || size > out->NormalizedNameSize) return status;
    out->NormalizedName[0] = L'\\';
    for (size_t i = 0; i < opened->spelled.size(); ++i) out->NormalizedName[i + 1] = opened->spelled[i] == L'/' ? L'\\' : opened->spelled[i];
    out->NormalizedNameSize = UINT16(size); return status;
  }
  static std::optional<std::string> remapPath(const std::string& path, const std::string& source, const std::string& target) {
    const auto name = wide(path), from = wide(source);
    if (name.size() < from.size() || CompareStringOrdinal(name.data(), int(from.size()), from.data(), int(from.size()), TRUE) != CSTR_EQUAL) return std::nullopt;
    if (name.size() > from.size() && name[from.size()] != L'/') return std::nullopt;
    return utf8(wide(target) + name.substr(from.size()));
  }
  NTSTATUS refreshFile(File* file, bool uncached = false) {
    // An append must not reserve its EOF from the lookup cache: an older read
    // may have populated that cache while the previous write was in flight.
    const uint64_t generation = cacheGeneration();
    const Result found = uncached ? call(statCall(file->path)) : stat(file->path);
    if (!found.ok()) return found.error == "drive_not_found" ? STATUS_FILE_DELETED : statusFor(found.error, true);
    bool changed;
    { std::lock_guard lock(file->mutex);
      changed = file->fetchedSize != int64_t(found.entry.size) || file->fetchedModified != stamp(found.entry);
      const auto index = file->info.IndexNumber; fill(found.entry, file->path, file->info); file->info.IndexNumber = index; protecting(file);
      file->fetchedSize = int64_t(found.entry.size); file->fetchedModified = stamp(found.entry);
      // An answer from before a failed change does not say how that ended.
      file->known = file->known || generation == cacheGeneration(); file->metadataAt = file->known ? Clock::now() : Clock::time_point{};
    }
    if (changed) invalidatePath(file->path);
    propagateInfo(file);
    return STATUS_SUCCESS;
  }
  // A change that failed may be on the PC in part (`reached`: some of it is), or its answer came too late. What was known of the file
  // counts no more: whoever looks next, by this handle or another, asks the PC.
  void doubt(File* file, bool reached) {
    { std::lock_guard lock(file->mutex); file->known = false; file->dirty = file->dirty || reached; file->fetchedSize = -1; file->metadataAt = Clock::time_point{}; ++file->mutation; }
    propagateInfo(file);
  }
  // What a program is told of its file by a call that asked the PC for something else.
  NTSTATUS told(File* file, FSP_FSCTL_FILE_INFO* info) {
    bool known; { std::lock_guard lock(file->mutex); known = file->known; }
    if (!known) { const NTSTATUS status = refreshFile(file, true); if (!NT_SUCCESS(status)) return status; }
    std::lock_guard lock(file->mutex); *info = file->info; return STATUS_SUCCESS;
  }
  void propagateInfo(File* file) {
    FSP_FSCTL_FILE_INFO info; int64_t fetchedSize, fetchedModified; Clock::time_point at; bool known;
    { std::lock_guard lock(file->mutex); info = file->info; fetchedSize = file->fetchedSize; fetchedModified = file->fetchedModified; at = file->metadataAt; known = file->known; }
    std::lock_guard filesLock(filesMutex_);
    for (auto* other : files_) {
      if (other == file || other->invalid) continue;
      if (!samePath(file->path, other->path)) continue;
      std::lock_guard lock(other->mutex); const auto index = other->info.IndexNumber; other->info = info; other->info.IndexNumber = index;
      other->fetchedSize = fetchedSize; other->fetchedModified = fetchedModified; other->metadataAt = at; other->known = known;
    }
  }

  void buildSecurity() {
    // Owner (the session user) and SYSTEM / Administrators may use the volume; nobody else, even
    // with the UNC name: full control, no inheritance flags needed (the volume has no ACL storage).
    const std::wstring text = volumeSecurityText(options_.ownerSid);
    if (text.empty()) return;
    PSECURITY_DESCRIPTOR descriptor = nullptr; ULONG size = 0;
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(text.c_str(), SDDL_REVISION_1, &descriptor, &size) && descriptor) {
      sd_.assign(static_cast<BYTE*>(descriptor), static_cast<BYTE*>(descriptor) + size); LocalFree(descriptor);
    }
  }
  NTSTATUS copySecurity(PSECURITY_DESCRIPTOR out, SIZE_T* size) {
    if (sd_.empty()) return STATUS_ACCESS_DENIED;  // fail closed: never serve a volume without an owner
    if (size) {
      if (sd_.size() > *size) { *size = sd_.size(); return STATUS_BUFFER_OVERFLOW; }
      *size = sd_.size(); if (out) memcpy(out, sd_.data(), sd_.size());
    }
    return STATUS_SUCCESS;
  }
  static FSP_FILE_SYSTEM_INTERFACE& interface_() {
    static FSP_FILE_SYSTEM_INTERFACE table = [] {
      FSP_FILE_SYSTEM_INTERFACE t{};
      t.GetVolumeInfo = [](FSP_FILE_SYSTEM* f, FSP_FSCTL_VOLUME_INFO* i) { return self(f)->getVolumeInfo(i); };
      t.GetSecurityByName = [](FSP_FILE_SYSTEM* f, PWSTR n, PUINT32 a, PSECURITY_DESCRIPTOR d, SIZE_T* s) { return self(f)->getSecurityByName(n, a, d, s); };
      t.Create = [](FSP_FILE_SYSTEM* f, PWSTR n, UINT32 o, UINT32 g, UINT32 a, PSECURITY_DESCRIPTOR d, UINT64 z, PVOID* c, FSP_FSCTL_FILE_INFO* i) { return named(self(f)->create(n, o, g, a, d, z, c, i), c, i); };
      t.Open = [](FSP_FILE_SYSTEM* f, PWSTR n, UINT32 o, UINT32 g, PVOID* c, FSP_FSCTL_FILE_INFO* i) { return named(self(f)->open(n, o, g, c, i), c, i); };
      t.Overwrite = [](FSP_FILE_SYSTEM* f, PVOID c, UINT32 a, BOOLEAN r, UINT64 z, FSP_FSCTL_FILE_INFO* i) { return self(f)->overwrite(file(c), a, r, z, i); };
      t.Cleanup = [](FSP_FILE_SYSTEM* f, PVOID c, PWSTR n, ULONG fl) { self(f)->cleanup(file(c), n, fl); };
      t.Close = [](FSP_FILE_SYSTEM* f, PVOID c) { self(f)->close(file(c)); };
      t.Read = [](FSP_FILE_SYSTEM* f, PVOID c, PVOID b, UINT64 o, ULONG l, PULONG t2) { return self(f)->read(file(c), b, o, l, t2); };
      t.Write = [](FSP_FILE_SYSTEM* f, PVOID c, PVOID b, UINT64 o, ULONG l, BOOLEAN e, BOOLEAN k, PULONG t2, FSP_FSCTL_FILE_INFO* i) { return self(f)->write(file(c), b, o, l, e, k, t2, i); };
      t.Flush = [](FSP_FILE_SYSTEM* f, PVOID c, FSP_FSCTL_FILE_INFO* i) { return self(f)->flush(file(c), i); };
      t.GetFileInfo = [](FSP_FILE_SYSTEM* f, PVOID c, FSP_FSCTL_FILE_INFO* i) { return self(f)->getFileInfo(file(c), i); };
      t.SetBasicInfo = [](FSP_FILE_SYSTEM* f, PVOID c, UINT32 a, UINT64 ct, UINT64 at, UINT64 wt, UINT64 ch, FSP_FSCTL_FILE_INFO* i) { return self(f)->setBasicInfo(file(c), a, ct, at, wt, ch, i); };
      t.SetFileSize = [](FSP_FILE_SYSTEM* f, PVOID c, UINT64 z, BOOLEAN a, FSP_FSCTL_FILE_INFO* i) { return self(f)->setFileSize(file(c), z, a, i); };
      t.CanDelete = [](FSP_FILE_SYSTEM* f, PVOID c, PWSTR n) { return self(f)->canDelete(file(c), n); };
      t.Rename = [](FSP_FILE_SYSTEM* f, PVOID c, PWSTR n, PWSTR m, BOOLEAN r) { return self(f)->rename(file(c), n, m, r); };
      t.GetSecurity = [](FSP_FILE_SYSTEM* f, PVOID c, PSECURITY_DESCRIPTOR d, SIZE_T* s) { return self(f)->getSecurity(file(c), d, s); };
      t.SetSecurity = [](FSP_FILE_SYSTEM* f, PVOID c, SECURITY_INFORMATION si, PSECURITY_DESCRIPTOR d) { return self(f)->setSecurity(file(c), si, d); };
      t.ReadDirectory = [](FSP_FILE_SYSTEM* f, PVOID c, PWSTR p, PWSTR m, PVOID b, ULONG l, PULONG t2) { return self(f)->readDirectory(file(c), p, m, b, l, t2); };
      t.SetDelete = [](FSP_FILE_SYSTEM* f, PVOID c, PWSTR n, BOOLEAN d) { return self(f)->setDelete(file(c), n, d); };
      return t;
    }();
    return table;
  }
  static ShareFs* self(FSP_FILE_SYSTEM* f) { return static_cast<ShareFs*>(f->UserContext); }
  static File* file(PVOID c) { return static_cast<File*>(c); }

  void teardown() {
    if (!fs_) return;
    ending_ = true; { std::lock_guard lock(shownMutex_); }  // no new looker from here on, and one that is about to sleep has seen it
    shownChanged_.notify_all();
    FSP_FILE_SYSTEM* f = fs_; fs_ = nullptr;
    api_.removeMountPoint(f);
    if (dispatching_) { api_.stopDispatcher(f); dispatching_ = false; }
    if (looker_.joinable()) looker_.join();  // it waits for no answer any more (ask)
    api_.destroy(f);
  }

  // ---- backend access ----
  Call statCall(const std::string& path) const { Call c; c.op = Op::stat; c.share = options_.shareId; c.path = path; return c; }
  std::future<Result> submit(Call c) {
    // A read is of an open file, and its open has waited.
    if (c.op != Op::read && !settled(c)) return readyResult("drive_timeout");
    return backend_.submit(std::move(c));
  }
  // Deletions on their way that no program waits for: never more than the relay carries at once.
  std::mutex removalsMutex_; std::list<std::pair<std::string, std::shared_future<Result>>> removals_;
  void removeBehind(Call c) {
    const std::string path = c.path; const std::shared_future<Result> sent = submit(std::move(c)).share(); std::shared_future<Result> oldest;
    { std::lock_guard lock(removalsMutex_); removals_.emplace_back(path, sent); if (removals_.size() > maxInFlight) oldest = removals_.front().second; }
    if (oldest.valid()) (void)wait(oldest);
  }
  // The service works on several calls at once and keeps no order. What asks for a deleted name, for a folder above it or for
  // something in it goes out when that deletion is over, so a listing does not show it and its folder is empty. What makes a name
  // waits for every one, since a file can go by two (8.3): it must not take the new file. False: the PC was not done in time.
  bool settled(const Call& c) {
    for (const auto& one : before(c)) if (one.wait_for(options_.callTimeout) != std::future_status::ready) return false;
    return true;
  }
  std::vector<std::shared_future<Result>> before(const Call& c) {
    const bool every = c.path.empty() || c.op == Op::create || c.op == Op::rename; std::vector<std::shared_future<Result>> out;
    std::lock_guard lock(removalsMutex_);
    removals_.remove_if([](const auto& one) { return one.second.wait_for(std::chrono::seconds(0)) == std::future_status::ready; });
    for (const auto& [path, done] : removals_) if (every || remapPath(path, c.path, c.path) || remapPath(c.path, path, path)) out.push_back(done);
    return out;
  }
  template <class F> Result waitOn(F& future) {
    if (future.wait_for(options_.callTimeout) != std::future_status::ready) { Result r; r.error = "drive_timeout"; return r; }
    return future.get();
  }
  Result wait(std::future<Result>& future) { return waitOn(future); }
  const Result& wait(std::shared_future<Result>& future) {
    static const Result timeout = [] { Result r; r.error = "drive_timeout"; return r; }();
    if (future.wait_for(options_.callTimeout) != std::future_status::ready) return timeout;
    return future.get();
  }
  Result call(Call c) { auto future = submit(std::move(c)); return wait(future); }
  // A folder's list page by page. `whole` false: it is longer than anything lists here (the client stops at the same number).
  template <class F> Result pages(const std::string& path, std::vector<Entry>& all, bool& whole, F&& ask) {
    uint32_t cursor = 0;
    for (int count = 0; count < 200 && all.size() < maxListedEntries; ++count) {
      Call c; c.op = Op::list; c.share = options_.shareId; c.path = path; c.cursor = cursor;
      Result page = ask(std::move(c));
      if (!page.ok()) return page;
      all.insert(all.end(), page.entries.begin(), page.entries.end());
      if (!page.next) { whole = all.size() < maxListedEntries; break; }
      cursor = *page.next;
    }
    return {};
  }
  // Caller holds this file's mutation gate, including its allocation-only test.
  NTSTATUS setSizeLocked(File* file, uint64_t size) {
    if (revoked_) return STATUS_NETWORK_NAME_DELETED;
    if (readOnly_) return STATUS_MEDIA_WRITE_PROTECTED;
    const Wrote own(*this, file->path); Call c; c.op = Op::setsize; c.share = options_.shareId; c.path = file->path; c.size = size;
    const Result r = call(std::move(c)); invalidatePath(file->path);
    if (!r.ok()) { doubt(file, false); return statusFor(r.error, true); }
    {
      std::lock_guard lock(file->mutex);
      file->info.FileSize = size; file->info.AllocationSize = allocationFor(size); file->info.LastWriteTime = file->info.ChangeTime = toFileTime(nowMs()); file->dirty = true; file->known = true; file->fetchedSize = -1; file->metadataAt = Clock::now(); ++file->mutation;
    }
    propagateInfo(file);
    return STATUS_SUCCESS;
  }
  // Where the PC says no marks (an older app, or nothing out of the ordinary) a file has ARCHIVE and a folder none.
  UINT32 attributesOf(const Entry& e) const {
    if (e.dir) return FILE_ATTRIBUTE_DIRECTORY | (e.attributes < 0 ? 0 : UINT32(e.attributes & folderMarks));
    const UINT32 marks = (e.attributes < 0 ? FILE_ATTRIBUTE_ARCHIVE : UINT32(e.attributes & fileShown)) | (e.readOnly || readOnly_ ? FILE_ATTRIBUTE_READONLY : 0);
    return marks ? marks : FILE_ATTRIBUTE_NORMAL;
  }
  static int64_t stamp(const Entry& e) { return e.modified * 10000 + e.modifiedTicks; }
  // Marks and times: what `touch` changes.
  void describe(const Entry& e, FSP_FSCTL_FILE_INFO& info) const {
    info.FileAttributes = attributesOf(e); info.CreationTime = toFileTime(e.created) + UINT64(e.createdTicks);
    info.LastWriteTime = info.ChangeTime = info.LastAccessTime = toFileTime(e.modified) + UINT64(e.modifiedTicks);
  }
  void fill(const Entry& e, const std::string& path, FSP_FSCTL_FILE_INFO& info) const {
    info = FSP_FSCTL_FILE_INFO{}; describe(e, info);
    info.FileSize = e.dir ? 0 : e.size; info.AllocationSize = e.dir ? 0 : allocationFor(e.size);
    info.IndexNumber = indexNumber(path);
  }
  bool addEntry(File* directory, const std::wstring& name, const Entry& e, PNTSTATUS status) {
    (void)directory;
    std::vector<uint8_t> raw(sizeof(FSP_FSCTL_DIR_INFO) + name.size() * sizeof(WCHAR), 0);
    auto* info = reinterpret_cast<FSP_FSCTL_DIR_INFO*>(raw.data());
    info->Size = UINT16(raw.size()); fill(e, std::string(), info->FileInfo);
    info->FileInfo.IndexNumber = indexNumber(utf8(name) + (e.dir ? "/" : ""));
    memcpy(info->FileNameBuf, name.data(), name.size() * sizeof(WCHAR));
    return api_.fillDirectoryBuffer(&directory->dirBuffer, info, status) != FALSE;
  }

  // ---- lookup and listing caches (FileInfoTimeout-sized, the same bound as WinFsp's own FileInfo/DirInfo caching; every
  // mutation through this volume clears both). A listing also fills the lookups of its entries: a folder view lists, then looks
  // up every entry, one round trip each (drive_winfsp_bench: 500 files, 503 requests). An answer to a request that
  // was sent before a mutation cleared the caches is used but never cached (`generation`): it may predate that mutation.
  struct Looked { Result result; Clock::time_point at; };
  struct Listing { std::vector<Entry> entries; Clock::time_point at; };
  std::mutex statMutex_; std::map<std::string, Looked> stats_; std::map<std::string, Listing> listings_; size_t listedEntries_ = 0; uint64_t generation_ = 0;
  static constexpr size_t maxStats = 4096, maxListedEntries = 20000;
  uint64_t cacheGeneration() { std::lock_guard lock(statMutex_); return generation_; }
  Result stat(const std::string& path) {
    const auto ttl = std::chrono::milliseconds(options_.fileInfoTimeoutMs); uint64_t generation;
    { std::lock_guard lock(statMutex_); const auto found = stats_.find(path); if (found != stats_.end() && Clock::now() - found->second.at < ttl) return found->second.result; generation = generation_; }
    ++statCalls;
    Result fresh = call(statCall(path)); rememberLook(path, fresh, generation);
    return fresh;
  }
  // The same, but only when the PC would let the file be written now; else what a write would answer. Asked anew each time.
  Result writable(const std::string& path) {
    const uint64_t generation = cacheGeneration(); Call ask = statCall(path); ask.write = true;
    Result fresh = call(std::move(ask)); rememberLook(path, fresh, generation);
    return fresh;
  }
  // Failures other than "not there" are never cached: the next try asks again.
  void rememberLook(const std::string& path, const Result& fresh, uint64_t generation) {
    if (!fresh.ok() && fresh.error != "drive_not_found") return;
    std::lock_guard lock(statMutex_); if (generation != generation_) return;
    if (stats_.size() > maxStats) stats_.clear();
    stats_[path] = {fresh, Clock::now()};
  }
  bool listed(const std::string& path, std::vector<Entry>& out) {
    std::lock_guard lock(statMutex_); const auto found = listings_.find(path);
    if (found == listings_.end() || Clock::now() - found->second.at >= std::chrono::milliseconds(options_.fileInfoTimeoutMs)) return false;
    out = found->second.entries; return true;
  }
  void rememberListing(const std::string& path, const std::vector<Entry>& entries, uint64_t generation) {
    std::lock_guard lock(statMutex_); if (generation != generation_) return;
    const auto now = Clock::now();
    if (listedEntries_ + entries.size() > maxListedEntries) { listings_.clear(); listedEntries_ = 0; }
    if (entries.size() <= maxListedEntries) { if (const auto old = listings_.find(path); old != listings_.end()) listedEntries_ -= old->second.entries.size(); listings_[path] = {entries, now}; listedEntries_ += entries.size(); }
    if (entries.size() > maxStats) return;
    if (stats_.size() + entries.size() > maxStats) stats_.clear();
    for (const auto& e : entries) { Result r; r.entry = e; stats_[path.empty() ? e.name : path + "/" + e.name] = {std::move(r), now}; }
  }
  void clearStats() { std::lock_guard lock(statMutex_); stats_.clear(); listings_.clear(); listedEntries_ = 0; ++generation_; }

  // ---- folders that are open here ("Folders that are open" in the document) ----
  // Windows tells a folder's window by itself what the desktop changes in it, and it cannot know what the PC does there. So every folder that
  // is open to be listed or watched is kept with the names Windows knows in it, and every lookEvery the PC is asked for the folder's own
  // time, which moves with each name that comes, goes or changes. When it has moved, the folder is listed and compared, and Windows is told
  // the difference. One thread does this for the share, one question after the other. While no folder is open it sleeps and asks nothing.
  static constexpr size_t maxLooked = 8, noticeBytes = 32768; static constexpr unsigned restLooks = 15, workLooks = 6;
  std::mutex shownMutex_; std::condition_variable shownChanged_; std::map<std::wstring, std::shared_ptr<Shown>> shown_;  // by the path in capitals
  uint64_t opens_ = 0; std::thread looker_; std::atomic<bool> ending_{false};

  void enter(File* file) {
    if (!api_.notifies() || (file->spelled.empty() && !file->path.empty())) return;  // Windows could not be told
    std::lock_guard lock(shownMutex_); if (ending_) return;
    auto& folder = shown_[capitals(wide(file->path))]; if (!folder) { folder = std::make_shared<Shown>(); folder->path = file->path; }
    if (!folder->handles++) folder->spelled = file->spelled;
    folder->order = ++opens_; folder->away = folder->rest = 0; file->shown = folder;
    if (!looker_.joinable()) try { looker_ = std::thread([this, volume = fs_] { lookOn(volume); }); } catch (...) { }  // no thread to be had: the next folder tries again
    shownChanged_.notify_all();
  }
  void leave(File* file) {
    const auto folder = std::exchange(file->shown, nullptr); if (!folder) return;
    std::lock_guard lock(shownMutex_); if (--folder->handles) return;
    auto drop = shown_.find(capitals(wide(folder->path))); if (drop == shown_.end() || drop->second != folder) return;
    if (folder->listed) {
      // A window lists with one handle and watches with another: what it was told is kept until the second look from now.
      size_t closed = 0; for (auto it = shown_.begin(); it != shown_.end(); ++it) if (!it->second->handles) { ++closed; if (it->second->order < drop->second->order) drop = it; }
      if (closed <= maxLooked) return;
    }
    shown_.erase(drop);
  }
  void lookOn(FSP_FILE_SYSTEM* volume) {
    const auto longest = std::max(options_.lookEvery, std::chrono::milliseconds(30000)); auto pause = options_.lookEvery;
    std::unique_lock lock(shownMutex_);
    for (;;) {
      if (shown_.empty()) { pause = options_.lookEvery; shownChanged_.wait(lock, [this] { return ending_ || !shown_.empty(); }); }
      if (shownChanged_.wait_for(lock, pause, [this] { return ending_.load(); })) return;
      std::vector<std::shared_ptr<Shown>> open;
      try { open.reserve(shown_.size()); } catch (...) { continue; }  // no memory for it now
      for (auto it = shown_.begin(); it != shown_.end();) {
        const auto& folder = it->second;
        if (folder->handles) open.push_back(folder); else if (++folder->away > 1) { it = shown_.erase(it); continue; }
        ++it;
      }
      std::sort(open.begin(), open.end(), [](const auto& a, const auto& b) { return a->order > b->order; });
      if (open.size() > maxLooked) open.resize(maxLooked);
      lock.unlock(); const auto from = Clock::now();
      for (const auto& folder : open) try { if (!look(volume, *folder)) break; } catch (...) { }
      // The looks take a fifth of the time at most, however slowly the PC answers or long the folders are.
      pause = std::clamp(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - from) * 4, options_.lookEvery, longest);
      lock.lock();
    }
  }
  // False: nothing more is asked in this round, because there is no channel or no room, or the drive goes.
  bool look(FSP_FILE_SYSTEM* volume, Shown& f) {
    Call list; list.op = Op::list; list.share = options_.shareId;
    { std::lock_guard lock(shownMutex_); if (!f.whole || (f.rest && f.rest--)) return true; list.path = f.path; }
    const Result now = ask(statCall(list.path)); if (!now.ok()) return refused(f, now.error);
    const int64_t time = stamp(now.entry); bool moved;
    {
      std::lock_guard lock(shownMutex_); moved = f.listed && f.time != time;
      if (f.path != list.path || !f.handles || (f.listed && !moved && !f.again)) return true;
      // Never between two pages that a program reads (Reading), nor before a deletion from here is over. While the desktop itself works in the
      // folder its time moves with every file: then only one look in workLooks lists it.
      if (f.listings || !before(list).empty() || (f.listed && std::exchange(f.worked, false) && ++f.waited < workLooks)) return true;
      f.waited = 0; f.looked = true; ++f.listings;
    }
    struct Over { ShareFs& fs; Shown& f; ~Over() { { std::lock_guard lock(fs.shownMutex_); f.looked = false; over(f); } fs.shownChanged_.notify_all(); } } ended{*this, f};
    const uint64_t generation = cacheGeneration(); std::vector<Entry> all; bool whole = false, left = false;
    const Result last = pages(list.path, all, whole, [this](Call c) { return ask(std::move(c)); }); if (!last.ok()) return refused(f, last.error);
    auto next = byName(all);
    std::lock_guard lock(shownMutex_); if (f.path != list.path || !f.handles) return true;
    if (!whole) { f.whole = f.listed = false; f.names.clear(); return true; }
    const auto news = compare(f, next, left); const bool tells = f.listed && !news.empty();
    // What is remembered here goes first: a window asks for a new name as soon as it hears of it.
    if (tells) renew(list.path, all, generation); else rememberListing(list.path, all, generation);
    if (tells && !tell(volume, f, news)) return true;  // the next look finds the same
    // After news it is listed once more: the PC's clock may stand still between two changes, and a new file may still grow.
    f.again = left || (moved && !news.empty()); f.names = std::move(next); f.listed = true; f.time = time;
    return true;
  }
  // A look waits no longer than a program would, and not at all once the drive goes.
  Result ask(Call c) {
    c.look = true; auto answer = backend_.submit(std::move(c)); const auto until = Clock::now() + options_.callTimeout;
    while (answer.wait_for(std::chrono::milliseconds(20)) != std::future_status::ready) if (ending_ || Clock::now() >= until) { Result r; r.error = ending_ ? "drive_unavailable" : "drive_timeout"; return r; }
    return answer.get();
  }
  // What the PC refuses for this folder alone (it is gone, or its disk is) is not asked again at once.
  bool refused(Shown& f, const std::string& error) {
    if (error == "drive_unavailable" || error == "drive_busy" || error == "drive_timeout" || error == "drive_share_unknown") return false;
    std::lock_guard lock(shownMutex_); f.rest = restLooks; return true;
  }
  static Names byName(const std::vector<Entry>& all) {
    Names out;
    for (const auto& e : all) try {
      // A phone may have two names that differ in their letters only: of those the same one counts in every listing, whatever its order.
      auto& known = out[capitals(wide(e.name))]; if (known.entry.name.empty() || e.name < known.entry.name) known.entry = e;
    } catch (...) { }
    return out;
  }
  struct News { std::wstring name; DWORD action, filter; };
  // How a listing differs from what Windows knows. A name that the desktop was changing meanwhile stays as it is known (`left`): Windows tells
  // of that by itself, and the listing may be from before it or after it.
  static std::vector<News> compare(const Shown& f, Names& next, bool& left) {
    for (const auto& [key, own] : f.own) {
      if (own.written) if (const auto now = next.find(key); now != next.end()) now->second.sure = false;
      if (!own.underway && !own.crossed) continue;
      left = true; if (const auto known = f.names.find(key); known != f.names.end()) next[key] = known->second; else next.erase(key);
    }
    // What the desktop does between two pages of a listing moves the PC's list, and a name at their border may then be in neither page. So
    // a name that is missing here says nothing yet: the next listing, which `left` asks for, tells what is gone.
    if (left) for (const auto& [key, known] : f.names) next.try_emplace(key, known);
    std::vector<News> news;
    const auto say = [&](const Entry& e, DWORD action, DWORD filter = 0) { news.push_back({wide(e.name), action, filter ? filter : DWORD(e.dir ? FILE_NOTIFY_CHANGE_DIR_NAME : FILE_NOTIFY_CHANGE_FILE_NAME)}); };
    for (const auto& [key, known] : f.names) if (!next.count(key)) say(known.entry, FILE_ACTION_REMOVED);
    for (const auto& [key, found] : next) {
      const auto known = f.names.find(key); if (known == f.names.end()) { say(found.entry, FILE_ACTION_ADDED); continue; }
      const Entry &was = known->second.entry, &is = found.entry;
      if (was.name != is.name || was.dir != is.dir) { say(was, FILE_ACTION_REMOVED); say(is, FILE_ACTION_ADDED); continue; }
      if (!known->second.sure) continue;
      DWORD filter = was.attributes != is.attributes || was.readOnly != is.readOnly ? FILE_NOTIFY_CHANGE_ATTRIBUTES : 0;
      if (!is.dir) filter |= (was.size != is.size ? FILE_NOTIFY_CHANGE_SIZE : 0) | (stamp(was) != stamp(is) ? FILE_NOTIFY_CHANGE_LAST_WRITE : 0);  // a folder's time moves with what is in it
      if (filter) say(is, FILE_ACTION_MODIFIED, filter);
    }
    return news;
  }
  // False: Windows was not told, because a rename is on its way (its names hold still while they are told), or the drive goes. Waits for neither.
  bool tell(FSP_FILE_SYSTEM* volume, const Shown& f, const std::vector<News>& news) {
    std::wstring folder = L"\\" + f.spelled; std::replace(folder.begin(), folder.end(), L'/', L'\\'); if (folder.size() > 1) folder += L'\\';
    std::vector<std::vector<uint8_t>> parts(1); DWORD last = 0;
    for (const auto& one : news) {
      const auto name = folder + one.name; const size_t size = sizeof(FSP_FSCTL_NOTIFY_INFO) + name.size() * sizeof(WCHAR), step = (size + 7) & ~size_t(7);
      // Windows may work on two parts at once: a name that goes and comes in other letters is told in one.
      if (parts.back().size() + step > noticeBytes && !(last == FILE_ACTION_REMOVED && one.action == FILE_ACTION_ADDED)) parts.emplace_back();
      auto& part = parts.back(); const size_t at = part.size(); part.resize(at + step); last = one.action;
      auto* info = reinterpret_cast<FSP_FSCTL_NOTIFY_INFO*>(part.data() + at); info->Size = UINT16(size); info->Filter = one.filter; info->Action = one.action;
      memcpy(info->FileNameBuf, name.data(), name.size() * sizeof(WCHAR));
    }
    if (!NT_SUCCESS(api_.notifyBegin(volume, 0))) return false;
    NTSTATUS status = STATUS_SUCCESS;
    for (auto& part : parts) if (NT_SUCCESS(status)) status = api_.notify(volume, reinterpret_cast<FSP_FSCTL_NOTIFY_INFO*>(part.data()), part.size());
    while (api_.notifyEnd(volume) == STATUS_INSUFFICIENT_RESOURCES && !ending_) Sleep(10);  // until it is said, no rename goes on
    return NT_SUCCESS(status);
  }
  void renew(const std::string& path, const std::vector<Entry>& all, uint64_t generation) {
    { std::lock_guard lock(statMutex_); const bool same = generation == generation_; stats_.clear(); listings_.clear(); listedEntries_ = 0; generation = ++generation_; if (!same) return; }
    rememberListing(path, all, generation);
  }
  static void over(Shown& f) {
    if (--f.listings) return;
    for (auto it = f.own.begin(); it != f.own.end();) { it->second.crossed = it->second.written = false; if (it->second.underway) ++it; else it = f.own.erase(it); }
  }
  // A program's own listing. It never mixes with one of a look: the PC keeps one list of a folder for the later pages, and a newer one between
  // two pages may hide a name. What the first one says is what Windows knows from then on.
  struct Reading {
    ShareFs& fs; const std::shared_ptr<Shown> folder; int64_t time = 0;
    Reading(ShareFs& owner, File* file) : fs(owner), folder(file->shown) {
      if (!folder) return;
      { std::lock_guard lock(file->mutex); time = file->fetchedModified; }
      std::unique_lock lock(fs.shownMutex_); fs.shownChanged_.wait(lock, [this] { return !folder->looked || fs.ending_; }); ++folder->listings;
    }
    void got(const std::vector<Entry>& all, bool whole) {
      if (!folder) return;
      { std::lock_guard lock(fs.shownMutex_); folder->whole = whole; if (!whole) { folder->listed = false; folder->names.clear(); } if (!whole || folder->listed) return; }
      auto next = byName(all); bool left = false;
      std::lock_guard lock(fs.shownMutex_); if (folder->listed) return;
      (void)compare(*folder, next, left); folder->names = std::move(next); folder->listed = true; folder->again = left; folder->time = time;
    }
    ~Reading() { if (folder) { std::lock_guard lock(fs.shownMutex_); over(*folder); } }
  };
  // The open folder that a path lies in, and the path's name there in capitals.
  std::shared_ptr<Shown> above(const std::string& path, std::wstring& name) {
    if (shown_.empty() || path.empty()) return {};
    const auto whole = capitals(wide(path)); const auto cut = whole.rfind(L'/'); const bool top = cut == std::wstring::npos;
    const auto found = shown_.find(top ? std::wstring() : whole.substr(0, cut)); if (found == shown_.end()) return {};
    name = top ? whole : whole.substr(cut + 1); return found->second;
  }
  // A name that is made, deleted or renamed from here, from before the PC hears of it until its answer. Windows tells that by itself, so it
  // is no news: afterwards the name is known as it is then.
  struct Mine {
    ShareFs& fs; const std::string path; std::shared_ptr<Shown> begun; std::wstring name; std::optional<Entry> now; bool changed = false;
    Mine(ShareFs& owner, const std::string& of) : fs(owner), path(of) {
      std::lock_guard lock(fs.shownMutex_); begun = fs.above(path, name); if (!begun) return;
      auto& own = begun->own[name]; ++own.underway; own.crossed = own.crossed || begun->listings;
    }
    void is(std::optional<Entry> entry) { now = std::move(entry); changed = true; }
    ~Mine() {
      std::lock_guard lock(fs.shownMutex_);
      if (begun) if (const auto own = begun->own.find(name); own != begun->own.end() && !--own->second.underway && !begun->listings) begun->own.erase(own);
      try {
        const auto folder = fs.above(path, name); if (!folder) return;  // it may have been opened meanwhile
        if (folder->listings) folder->own[name].crossed = true;
        if (!changed || (!folder->listed && !folder->listings)) return;
        folder->worked = true;
        if (now) folder->names[name] = {*now, false}; else { folder->names.erase(name); folder->again = true; }  // a deletion that the PC refused comes back
      } catch (...) { }
    }
  };
  // What a file holds, its time or its marks are changed from here: the next listing is believed without a word about them.
  struct Wrote {
    ShareFs& fs; const std::string path;
    Wrote(ShareFs& owner, const std::string& of) : fs(owner), path(of) { fs.wrote(path); }
    ~Wrote() { try { fs.wrote(path); } catch (...) { } }
  };
  void wrote(const std::string& path) {
    std::lock_guard lock(shownMutex_); std::wstring name; const auto folder = above(path, name); if (!folder) return;
    if (const auto known = folder->names.find(name); known != folder->names.end()) known->second.sure = false;
    if (folder->listings) folder->own[name].written = true;
  }
  // A folder renamed from here: what is open in it goes by the new name.
  void renameShown(const std::string& source, const std::string& target) {
    std::lock_guard lock(shownMutex_); std::vector<std::shared_ptr<Shown>> moved;
    for (auto it = shown_.begin(); it != shown_.end();) {
      const auto path = remapPath(it->second->path, source, target); if (!path) { ++it; continue; }
      it->second->path = *path; it->second->spelled = wide(target) + it->second->spelled.substr(wide(source).size()); moved.push_back(it->second); it = shown_.erase(it);
    }
    for (const auto& folder : moved) shown_[capitals(wide(folder->path))] = folder;
  }

  // ---- read cache: aligned blocks, shared between callers, keyed by file identity ----
  struct BlockKey { std::string path; uint64_t index, size; int64_t modified; bool operator<(const BlockKey& o) const { return std::tie(path, index, size, modified) < std::tie(o.path, o.index, o.size, o.modified); } bool operator==(const BlockKey& o) const { return std::tie(path, index, size, modified) == std::tie(o.path, o.index, o.size, o.modified); } };
  std::mutex cacheMutex_; std::map<BlockKey, std::shared_future<Result>> blocks_; std::list<BlockKey> order_;
  std::shared_future<Result> blockFuture(const std::string& path, uint64_t index, uint64_t size, int64_t modified) {
    const BlockKey key{path, index, size, modified};
    std::lock_guard lock(cacheMutex_);
    const auto found = blocks_.find(key);
    if (found != blocks_.end()) { order_.remove(key); order_.push_back(key); return found->second; }
    Call c; c.op = Op::read; c.share = options_.shareId; c.path = path; c.offset = index * options_.blockBytes;
    c.length = uint32_t(std::min<uint64_t>(options_.blockBytes, size - c.offset));
    std::shared_future<Result> future = submit(std::move(c)).share();
    blocks_[key] = future; order_.push_back(key);
    while (blocks_.size() > options_.cacheBlocks && !order_.empty()) { blocks_.erase(order_.front()); order_.pop_front(); }
    return future;
  }
  void dropBlock(const std::string& path, uint64_t index, uint64_t size, int64_t modified) {
    std::lock_guard lock(cacheMutex_); const BlockKey key{path, index, size, modified}; blocks_.erase(key); order_.remove(key);
  }
  void invalidatePath(const std::string& path) {
    clearStats();
    std::lock_guard lock(cacheMutex_);
    for (auto it = blocks_.begin(); it != blocks_.end();) if (samePath(it->first.path, path)) { order_.remove(it->first); it = blocks_.erase(it); } else ++it;
  }
  void clearCaches() { clearStats(); std::lock_guard lock(cacheMutex_); blocks_.clear(); order_.clear(); }
};
}
