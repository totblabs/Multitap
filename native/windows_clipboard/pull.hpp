#pragma once
// Paste-pull profile (pull-on-paste of files and folder trees), declarations. The implementation is
// pull_impl.inl, included by clipboard.cpp. Like RDP and AnyDesk, copying announces only a manifest; the bytes of
// a file cross when the user pastes: the receiving side publishes an OLE data object with virtual files
// (FileGroupDescriptorW + FileContents streams) and each IStream::Read asks the offering side for the bytes.
#include "clipboard.hpp"
#include <objidl.h>
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <map>
#include <mutex>

namespace multitap::clipboard {
// ---- Hard bounds of the profile -------------------------------------------------------------------------
// Offers kept by the offering peer (and the relay) per direction: the latest two, and up to maxPastingOffers while pastes are reading
// every older one.
inline constexpr size_t maxLiveOffers = 2, maxPastingOffers = 4;
// Sets of files dropped on the desktop's picture (file-drop-v1): the desktop has the latest four at work at once, each on a thread of
// its own. The PC and the relay keep more, so the desktop alone decides which one is over.
inline constexpr size_t maxLiveDrops = 4, maxKeptDrops = 8;
// Copies up to this size stay on the push model (CF_HDROP published as soon as the copy arrives, so every
// application can paste them); larger ones are offered and pulled. Folders count with their entries.
inline constexpr uint64_t pushBelowBytes = 16ull * 1024 * 1024;
inline constexpr size_t pushBelowEntries = 256;
// A pull id the relay accepts: pullc-<n> from the client, pullh-<n> from the Host, n rising per requester.
inline bool pullRequestId(const std::string& id) {
  if (id.size() < 7 || id.size() > 15 || id.compare(0, 4, "pull") != 0 || (id[4] != 'c' && id[4] != 'h') || id[5] != '-' || id[6] < '1' || id[6] > '9') return false;
  for (size_t i = 7; i < id.size(); ++i) if (id[i] < '0' || id[i] > '9') return false;
  return true;
}
// The id of one set of dropped files (file-drop-v1): drop-<n>, n rising within the session.
inline bool dropRequestId(const std::string& id) {
  if (id.size() < 6 || id.size() > 14 || id.compare(0, 5, "drop-") != 0 || id[5] < '1' || id[5] > '9') return false;
  for (size_t i = 6; i < id.size(); ++i) if (id[i] < '0' || id[i] > '9') return false;
  return true;
}
// The id of one set of files dragged out of the desktop's picture (file-drag-v1): grab-<n>, n rising within the session.
inline bool grabRequestId(const std::string& id) {
  return id.size() >= 6 && id.size() <= 14 && id.compare(0, 5, "grab-") == 0 && dropRequestId("drop-" + id.substr(5));
}

// ---- On paste (a copy is silent, data moves when pasted) --------------------------------------------------
// Text (and rich text) up to this many bytes of UTF-8, and images up to this many bytes of PNG, are still pushed at copy time (silently);
// anything bigger is offered and rendered when an application asks for it. Files and folders are never pushed in such a pair.
inline constexpr uint64_t pushTextBytes = 1ull * 1024 * 1024;
inline constexpr uint64_t pushImageBytes = 8ull * 1024 * 1024;
// A set of files is also offered as CF_HDROP (for applications that cannot take virtual files) when it is no larger than this: the
// application's GetData(CF_HDROP) blocks while everything is pulled into the private transfer folder. A larger set is virtual files only.
inline constexpr uint64_t hdropCompatBytes = 16ull * 1024 * 1024;
inline constexpr size_t hdropCompatEntries = 256;
// A staged copy made for CF_HDROP is reused by a further paste of the same offer for this long.
inline constexpr std::chrono::minutes hdropReuse{10};
// A paste reads files one after another; the next file up to this size is asked for while the current one is still being read. It fits
// the sender's window (ack_window.hpp: 1 MiB, 32 units), so the sender completes it without waiting for any acknowledgement.
inline constexpr uint64_t prefetchBytes = 1024 * 1024;
// How many files a pull-queue pair asks for ahead (the relay's pull queue: pull-queue-4-v1); a released pair asks for one at a time.
inline constexpr size_t maxPrefetchDepth = 4;
// A served file is read in blocks of this many formats chunks (about 1 MiB): one open and identity check per block in
// SourceOffer::Reader instead of one per chunk, and the client's serving reads one block per platform call (pullRead).
inline constexpr size_t readAheadChunks = 22;

// ---- Offering side ------------------------------------------------------------------------------------
// Whether a capture of these paths should be offered (pulled on paste) rather than pushed: it has more than
// pushBelowBytes of file data or pushBelowEntries entries. With `onPaste` (the on-paste revision) files and folders are always
// offered, never pushed; only a relative path a descriptor cannot hold still keeps it from being offered (the copy is then refused).
bool shouldOffer(const TreeScan& scan, bool onPaste = false);

// The manifest of a pull offer plus the identity of every file at copy time: volume serial, file ID, size and
// last write time. Files are opened lazily, only when a pull reads them, and a file that no longer matches fails
// that item with clipboard_selected_file_changed.
class PullOffer;
class SourceOffer {
 public:
  // The offer of a copy of another remote desktop that this process published on its own clipboard (desktop-copy-v1): its entries are the
  // other offer's, and a reader asks the other desktop for the bytes as a paste on this PC would. Nothing of it is kept on this PC. The
  // other offer must have its list already (PullOffer::awaitListFor); it lives as long as this one.
  static std::unique_ptr<SourceOffer> fromOffer(const std::string& id, std::shared_ptr<PullOffer> source);
  // The offer of an already walked tree (the caller decided with shouldOffer).
  static std::unique_ptr<SourceOffer> fromScan(const std::string& id, TreeScan scan);
  // The same, calling `progress` with the number of entries recorded so far every 256 entries (it may throw to abort): recording opens
  // every entry for its identity, which takes a while for a large tree.
  static std::unique_ptr<SourceOffer> fromScan(const std::string& id, TreeScan scan, const std::function<void(size_t entries)>& progress);
  // The offer of copied text, rich text or an image (on-paste revision): the bytes are kept in memory, a snapshot of the clipboard at
  // copy time, and served by item index (text 0, html 1; png 0). Returns nullptr when the snapshot holds none of them, or, with
  // `onlyWhenLarge`, when it is small enough to be pushed (pushTextBytes / pushImageBytes). Throws the usual limit reasons.
  static std::unique_ptr<SourceOffer> fromContent(const std::string& id, const Snapshot& snapshot, const Bounds& bounds, bool onlyWhenLarge);
  // "tree", "text", "richtext" or "image".
  const std::string& format() const;
  // Walks the CF_HDROP paths exactly like scanTree (folders, empty folders, links skipped) and records identity.
  static std::unique_ptr<SourceOffer> capture(const std::string& id, const std::vector<std::filesystem::path>& roots, const Bounds& bounds);
  ~SourceOffer();
  const std::string& id() const;
  // Staged virtual files (Snapshot::staged) the offer's entries live in: they are deleted when the offer goes.
  void keepAlive(std::shared_ptr<StagedSource> staged);
  // Every entry, parents first (kind file/dir, relative '\' path, size, attributes) and its last write time in
  // milliseconds since 1970 (mtimeMs()).
  const std::vector<Item>& items() const;
  int64_t mtimeMs(size_t entry) const;
  size_t tops() const; size_t skipped() const; uint64_t totalBytes() const;
  size_t fileCount() const;
  // The other desktop's offer this one passes on (fromOffer); empty for a copy of this PC.
  const std::shared_ptr<PullOffer>& source() const;
  // The copied paths themselves (what CF_HDROP named), for the "still the same copy" check of sameSelection.
  const std::vector<std::filesystem::path>& selection() const;
  // The entry (index into items()) of file ordinal `ordinal`, and the size of that file.
  size_t entryOfFile(size_t ordinal) const;
  uint64_t fileSize(size_t ordinal) const;

  // One pull: a sequential reader of file `ordinal` starting at `offset`, hashing what it hands out.
  class Reader {
   public:
    ~Reader();
    uint64_t size() const;
    uint64_t position() const;
    // Up to `length` bytes (0 only at the end). Throws clipboard_selected_file_changed, clipboard_file_locked,
    // clipboard_selected_file_unavailable.
    std::vector<uint8_t> next(size_t length);
    // SHA-256 (hex) of the bytes handed out by this reader; needs position() == size(). Re-checks that the file is
    // still the one that was offered (clipboard_selected_file_changed).
    std::string digest();
    // Asked while next() waits for another desktop's bytes (fromOffer): true ends the wait with clipboard_cancelled. Files of this PC
    // are never waited for. Set before the first next().
    void stopWhen(std::function<bool()> stopped);
   private:
    friend class SourceOffer;
    Reader();
    struct State; std::unique_ptr<State> state_;
  };
  std::unique_ptr<Reader> open(size_t ordinal, uint64_t offset) const;
 private:
  SourceOffer();
  struct State; std::unique_ptr<State> state_;
};

// Whether two lists of copied paths name the same items (order, case and a trailing separator do not matter). A copy is "still the
// same copy" when the clipboard names exactly the paths it named, whatever its sequence number says: Windows renumbers the clipboard
// for more than a new copy (another program adding a format, delayed rendering), and the user copying the same items again is the
// same copy too.
bool sameSelection(const std::vector<std::filesystem::path>& a, const std::vector<std::filesystem::path>& b);

// Deferred manifest (manifest-on-paste-v1, like RDP): a copy that is not small is announced without walking it; the walk happens when
// a paste asks for the list. A copy is walked at copy time only when it fits these bounds (the bounds under which the receiver also
// offers CF_HDROP, which needs the list when the copy is published).
inline constexpr size_t eagerManifestEntries = hdropCompatEntries;
inline constexpr uint64_t eagerManifestBytes = hdropCompatBytes;
// A deferred manifest request with no message from the offering side for this long fails (the walk sends progress at least every
// manifestProgressEvery while it runs).
inline constexpr std::chrono::milliseconds manifestIdle{30000};
inline constexpr std::chrono::milliseconds manifestProgressEvery{1000};

// The latest maxLiveOffers offers of one peer, the oldest that no paste is reading dropped first; ends with the session.
//
// A paste in progress keeps its offer (RDP keeps clipboard data locked for a
// paste the same way): an offer that served a range within pasteHold is "pasting". A newer copy does not
// end it: openCurrent still admits its next file although the clipboard selection changed, trimming and
// dropIdle() pass it over, and it leaves once the paste has been quiet for pasteHold: the relay's own idle
// bound for a paused paste (Explorer's "replace or skip" question waits for the user between two files).
//
// A deferred offer is kept as its copied paths only (addDeferred) until a paste asks for its list. The request is a paste: the copy is
// pasting from the moment its walk starts (listing), and materialize() puts the walked offer in its place. A later request for the same
// copy (the first answer was cut off, or refused by the receiver) is answered from that list without walking again.
// A copy of virtual files (an archive's contents, an attachment, a phone) that was too much to read at copy time has no paths either
// (addVirtual): the paste's walk reads it into a private folder first (stageDeferred). It is the same copy as long as the clipboard
// sequence is.
class OfferRegistry {
 public:
  static constexpr std::chrono::milliseconds pasteHold{15 * 60 * 1000};
  using Clock = std::chrono::steady_clock;
  // The negotiated on-paste profile binds a source to the clipboard selection
  // captured with it. Older profiles leave this unset and keep their lifetime.
  // `scope`: the session the copy was offered in (clear).
  void add(std::shared_ptr<SourceOffer> offer, std::optional<DWORD> sequence = {}, const std::string& scope = {});
  // A copy announced without its list: the copied paths and the clipboard sequence they were read at.
  void addDeferred(const std::string& id, std::vector<std::filesystem::path> selection, DWORD sequence, const std::string& scope = {});
  void addVirtual(const std::string& id, DWORD sequence, const std::string& scope = {});
  // Files dropped on the desktop's picture (file-drop-v1): a deferred copy that never was on the clipboard. Neither a copy made meanwhile
  // nor the number of copies ends it (dropIdle and the copies' bound pass it over); the latest maxKeptDrops are kept.
  void addDropped(const std::string& id, std::vector<std::filesystem::path> paths, const std::string& scope = {});
  // The same of files dragged here out of another desktop's window (desktop-drag-v1): that desktop's offer is passed on, as addRelayed.
  void addDropped(const std::string& id, std::shared_ptr<PullOffer> source, const std::string& scope = {});
  // A copy of another desktop's whose list is not here yet (SourceOffer::fromOffer): the paste asks the other desktop for it first.
  void addRelayed(const std::string& id, std::shared_ptr<PullOffer> source, DWORD sequence, const std::string& scope = {});
  // `listed`: the offer walked for an earlier request of this copy (null while it has no list yet). `selection` is empty for virtual files.
  // `dropped`: it does not depend on what the clipboard holds (addDropped). `relayed`: another desktop's copy (addRelayed).
  struct Deferred { std::vector<std::filesystem::path> selection; DWORD sequence = 0; std::shared_ptr<SourceOffer> listed; bool dropped = false;
                    std::shared_ptr<PullOffer> relayed; bool virtualFiles() const { return selection.empty() && !relayed; } };
  // The copy `id` if it was announced deferred (with its list once walked); nothing for any other id.
  std::optional<Deferred> deferred(const std::string& id) const;
  // A paste asks for the list of deferred copy `id`: it is pasting from now on (a newer copy does not drop it while it is walked).
  // False when that copy is no longer kept.
  bool listing(const std::string& id);
  // Puts the walked offer in place of deferred copy `id` (pasting from now on). False when that copy is no longer kept.
  bool materialize(const std::string& id, std::shared_ptr<SourceOffer> offer);
  // An offer with its list (a deferred copy that has none yet is not found).
  std::shared_ptr<SourceOffer> find(const std::string& id) const;
  // Admit a new range only while that copy is still selected, even before its
  // debounced change notification runs, or while that offer is pasting.
  // Metadata callbacks run outside our lock. A Reader already handed to a
  // paste retains its existing lifetime. An admitted range marks it pasting.
  // "Still selected": the clipboard sequence is the one the copy was read at, or (`currentSelection`, when given) the clipboard names
  // exactly the copied paths (sameSelection), or (`currentOffer`, for another desktop's copy) it is still that offer (publishedOffer).
  std::unique_ptr<SourceOffer::Reader> openCurrent(const std::string& id, size_t ordinal, uint64_t offset,
                                                 const std::function<DWORD()>& currentSequence,
                                                 const std::function<std::vector<std::filesystem::path>()>& currentSelection = {},
                                                 const std::function<std::shared_ptr<PullOffer>()>& currentOffer = {}) const;
  // A range of `id` is asked for and waits behind others: when that copy is still the one selected (as above) the paste has begun, and a
  // newer copy no longer ends it. Called where the clipboard may be read; openCurrent then needs no `currentSelection`.
  bool admit(const std::string& id, const std::function<DWORD()>& currentSequence,
             const std::function<std::vector<std::filesystem::path>()>& currentSelection = {}) const;
  // A paste that waits its turn goes on (pasteHold counts anew); one that is over, or never began, stays so.
  void hold(const std::string& id) const;
  // A range of `id` was served to its end (or is still being served): the paste goes on.
  void served(const std::string& id) const;
  bool pasting(const std::string& id) const;
  // This side's clipboard changed: the offers no paste is using leave (their ids come back, oldest
  // first, for the withdraw notice); a pasting one stays until it is quiet for pasteHold.
  std::vector<std::string> dropIdle();
  void remove(const std::string& id);
  // The offers of one session (`scope`), or all of them: a session that ends does not end the paste of the next one.
  void clear(const std::string& scope = {});
  size_t size() const;
  std::vector<std::string> ids() const;
  // Tests: the clock the hold is measured with.
  void setClockForTesting(std::function<Clock::time_point()> now) { std::lock_guard lock(mutex_); now_ = std::move(now); }
 private:
  // `offer` is null for a deferred copy, which has its `selection` instead.
  struct Kept { std::string id; std::shared_ptr<SourceOffer> offer; std::optional<DWORD> sequence; mutable std::optional<Clock::time_point> servedAt;
                std::vector<std::filesystem::path> selection; bool deferred = false; std::string scope; bool dropped = false;
                std::shared_ptr<PullOffer> relayed; };
  bool pastingLocked(const Kept& kept) const;
  void trimLocked();
  void keepDropped(Kept drop);
  mutable std::mutex mutex_; std::deque<Kept> offers_;
  std::function<Clock::time_point()> now_ = [] { return Clock::now(); };
};

// The paste of a deferred copy of virtual files: reads them into a private folder and lists that (its offer keeps the folder).
// `alive(items, bytes)` is called on this thread about every 100 ms while it reads (the item being read counts), then at every step
// of the walk; what it throws ends the paste and comes out of here. `stage` is stageVirtualFiles with the clipboard as its source.
std::shared_ptr<SourceOffer> stageDeferred(const std::string& offerId, const OfferRegistry::Deferred& copy, const std::filesystem::path& parent, const Bounds& bounds,
                                           const std::function<void(size_t items, uint64_t bytes)>& alive,
                                           const std::function<std::shared_ptr<StagedSource>(const VirtualStageOptions&)>& stage);

// ---- Receiving side -----------------------------------------------------------------------------------
// What the application provides: how a pull is asked for and acknowledged. These hooks are called from the
// thread that reads a stream (the clipboard's STA thread) or from the thread that delivers data; they must be
// quick and must not call back into the PullOffer while holding its own locks. `rangeId` names one requested
// range of one file; the application maps it to the relay's pull id.
struct PullHooks {
  // Asks for file `index` (ordinal among files) of the offer from `offset` to its end.
  std::function<void(uint64_t rangeId, const std::string& offerId, size_t index, uint64_t offset)> request;
  // The range is no longer wanted (the stream was released, repositioned, timed out or failed).
  std::function<void(uint64_t rangeId)> cancel;
  // A failure this library detected itself (timeout, hash mismatch, out-of-order data): the pull is over.
  std::function<void(uint64_t rangeId, size_t index, const std::string& reason)> failed;
  // The reader consumed whole chunks up to absolute offset `chunkEnd` of file `index`: cumulative acknowledgement.
  std::function<void(uint64_t rangeId, size_t index, uint64_t chunkEnd)> ackChunk;
  // The consumer started (true) or finished (false) an asynchronous operation on the data object
  // (IDataObjectAsyncCapability): Explorer does, and then shows its own copy progress.
  std::function<void(bool started)> operation;
  // Internal lifecycle outcome. EndOperation's HRESULT is the extraction result,
  // not proof that every advertised file was saved. The legacy bool hook stays.
  std::function<void(bool started, HRESULT result)> operationState;
  // An application is blocked waiting for data of this offer (true: the first reader began to wait; false: none waits any more). Raw
  // transitions, any thread: the application debounces them (a paste of many small files waits again and again).
  std::function<void(bool waiting)> waiting;
  // A deferred offer (createDeferred): something asked for the list, so ask the offering side for it (clipboard.manifest), and the
  // request is no longer wanted (clipboard.cancel; `reason` clipboard_cancelled when the paste gave up, clipboard_timeout when the offering
  // side was silent for manifestIdle). The answer comes back through deliverManifest / failManifest. One request at a time per offer: a
  // cancel always names the request asked for last, and a new one is asked for only after the cancel of the older one returned.
  std::function<void(const std::string& offerId)> manifest;
  std::function<void(const std::string& offerId, const std::string& reason)> manifestCancel;
};
// EndOperation's input HRESULT describes extraction outcome. S_FALSE and
// DROPEFFECT_NONE alone are not evidence of failure or cancellation.
inline const char* pullOperationFailure(HRESULT result) {
  if (!FAILED(result)) return nullptr;
  return result == E_ABORT || result == HRESULT_FROM_WIN32(ERROR_CANCELLED) ? "clipboard_cancelled" : "clipboard_transfer_failed";
}
struct PullTimeouts {
  // Longest wait of one IStream::Read with no byte arriving (also for a queued range that never starts).
  std::chrono::milliseconds idle{30000};
  // Two readers of one copy (pasted in two places at once) take turns: the one being served goes on this long before a waiting one's
  // turn. A turn costs a new request to the offering side, and a waiting reader's idle time runs meanwhile.
  std::chrono::milliseconds turn{2000};
};
// Optional only for a pending-clipboard delegate. Its GetData runs on the
// caller's owned delivery worker, with no detached render worker. allowed()
// binds the exact source/token/epoch lifetime; a paste that stopped waiting
// does not end the pull (its data serves the next paste).
// Defaults preserve every released OLE/file-offer behavior.
struct PullRenderPolicy {
  bool synchronous = false;
  std::function<bool()> allowed;
};
// How the data object is built.
struct PullOptions {
  // FD_PROGRESSUI in the file descriptors: Explorer shows its own copy dialog. Off when the application shows the progress itself (a pair of
  // the on-paste revision: the client card follows every paste); on for older pairs, so that nobody is left without any progress.
  bool explorerProgress = true;
  // Files and folders only: also offer CF_HDROP when the set fits hdropCompatBytes / hdropCompatEntries and every staged absolute path
  // stays below MAX_PATH. `stagingParent` is the private transfer parent, `storage` its receipt store (both from the caller; the
  // pulled copy is recorded there so that it expires like a pushed one). Empty parent: CF_HDROP is not offered.
  std::filesystem::path stagingParent;
  std::shared_ptr<Storage> storage;
  // Files asked for ahead of their reader: 1 for a released pair (one pull at a time), up to maxPrefetchDepth for a pull-queue pair.
  size_t prefetchDepth = 1;
  // CF_HDROP is refused (GetData fails at once, nothing is pulled) while this returns true. The client sets it to "its own window is in
  // front": then nobody on this PC is pasting, and whatever asks for CF_HDROP right after a copy in the remote desktop is a clipboard
  // monitor that ignores ExcludeClipboardContentFromMonitorProcessing; answering it would pull every file and show the transfer card on a
  // copy alone. A paste started from another window asks again and gets it. Unset: never refused.
  std::function<bool()> refuseHdrop;
};

// The receiver's view of one offer: the entries, the data object, and the ranges being pulled.
class PullOffer : public std::enable_shared_from_this<PullOffer> {
 public:
  // `entries`: every manifest entry, parents first; kind "file" or "dir"; name = relative path with '\';
  // `mtimeMs` per entry (same order). Throws on an invalid list.
  static std::shared_ptr<PullOffer> create(std::string offerId, std::vector<Item> entries, std::vector<int64_t> mtimeMs,
                                           PullHooks hooks, PullTimeouts timeouts = {}, PullOptions options = {});
  // An offer of text, rich text or an image (on-paste revision): `format` is "text", "richtext" or "image"; `items` are the data items
  // (text, html; png with width and height). The data object renders CF_UNICODETEXT / "HTML Format" / "PNG", CF_DIBV5 and CF_DIB on
  // demand: GetData blocks (pumping COM calls) until the item has been pulled and checked. Throws on an invalid list.
  static std::shared_ptr<PullOffer> createContent(std::string offerId, const std::string& format, std::vector<Item> items,
                                                  PullHooks hooks, PullTimeouts timeouts = {}, PullRenderPolicy renderPolicy = {});
  // A copy of files and folders announced without its list (manifest-on-paste-v1). The data object offers the virtual files at once;
  // the first GetData of the descriptor (or of a file) asks for the list through PullHooks::manifest and waits for it, pumping COM
  // calls, until deliverManifest, failManifest, no word from the offering side for manifestIdle, a newer copy or abortRenders. A failed
  // request is asked again by the next paste. Never CF_HDROP (a copy that is deferred is not small, or cannot be walked: treeFitsWithin).
  static std::shared_ptr<PullOffer> createDeferred(std::string offerId, PullHooks hooks, PullTimeouts timeouts = {}, PullOptions options = {});
  // The list of a deferred offer arrived (entries and write times as for create()); an invalid list fails the waiting request, and its
  // clipboard_* reason comes back (empty: the list is in place, or nothing waited for it).
  std::string deliverManifest(std::vector<Item> entries, std::vector<int64_t> mtimeMs);
  // The offering side refused or failed the request (its clipboard_* reason), or the request could not be sent.
  void failManifest(const std::string& reason);
  // The offering side is still walking (clipboard.manifest.progress): the idle clock restarts.
  void manifestProgress();
  // The offering side is at work on something else asked for before (another copy's list or file): it serves one thing after the
  // other, so what is asked for here (the list, a file) waits behind it and its idle clock restarts.
  void laneAlive();
  // Whether this offer still waits for its list.
  bool deferredPending() const;
  // A drop (file-drop-v1) wants to know what it puts down before it does: asks for the list of a deferred offer as a paste would and
  // waits up to `limit` for it, serving COM calls meanwhile. Empty: the list is there (listed). clipboard_timeout: it is still on its
  // way, the request goes on and the next one who asks for the list waits for the same answer. Anything else: the reason it failed with.
  std::string awaitList(std::chrono::milliseconds limit);
  // The list for another desktop's paste (SourceOffer::fromOffer): waited for as a paste here waits, `alive` called on this thread about
  // every 250 ms meanwhile. What it throws ends this wait alone and comes out of here. Empty when the list is there, else the reason.
  std::string awaitListFor(const std::function<void()>& alive);
  // What was asked for last (a list, a file) is for another desktop's paste, not for one on this PC: the session showing this PC's
  // transfers leaves it to the session that pastes.
  bool relayed() const;
  // Dropped on another desktop's window: from now on what is asked for is for that one, a list under way included, whose request is told
  // once more so that the session here learns it.
  void handOver();
  // The name the application shows for the desktop this copy was made in; it tells another desktop's session where a paste comes from.
  void madeIn(const std::string& desktop);
  std::string madeIn() const;
  // The list of a deferred offer (entries and write times as delivered); false while there is none.
  bool listed(std::vector<Item>& entries, std::vector<int64_t>& mtimeMs) const;
  // Whether CF_HDROP is offered (a small set, see PullOptions), and the copy for it made ahead: every file is pulled into the private
  // transfer folder now, so a program that asks for real files gets them without waiting. Empty on success, clipboard_timeout when
  // they are not all here within `limit`.
  bool realFiles() const;
  std::string prepareRealFiles(std::optional<std::chrono::milliseconds> limit = std::nullopt);
  ~PullOffer();
  const std::string& format() const;
  // Whether this offer's data object is still the clipboard; a blocking render (GetData) gives up when it is not. Set by
  // publishPullOffer; a stand-in clipboard sets its own. Unset: always current.
  void setCurrentCheck(std::function<bool()> current);
  // Ends what is blocked waiting for data. `reason` is a clipboard_* code (clipboard_cancelled for the user's cancel, clipboard_offer_expired
  // for a newer copy). With `streams` the pulls Explorer's streams started end too, and a stream that asks again within a few seconds is
  // refused with the same reason (the user cancelled the paste; Explorer must not carry on with the next file). Without it only the blocking
  // renders (GetData of CF_HDROP, text, image) end; a paste Explorer is already extracting keeps going.
  void abortRenders(const std::string& reason, bool streams);
  // A newer copy is about to replace this offer on the clipboard: the blocking renders end as with abortRenders(reason, false), except
  // a paste that already asked for the list of a deferred offer. That paste has begun (RDP locks a paste's data the same way): it keeps
  // waiting for its list although the clipboard changes meanwhile, until the list arrives, fails, goes quiet for manifestIdle, the
  // user cancels (abortRenders) or the offer is withdrawn.
  void supersedeRenders(const std::string& reason);
  // Whether a blocking render is running (GetData waiting for data).
  bool rendering() const;
  const std::string& id() const;
  size_t fileCount() const; uint64_t totalBytes() const;
  // The OLE data object (FileGroupDescriptorW, FileContents, Preferred DropEffect, ZoneIdentifier ...). AddRef'd.
  IDataObject* dataObject();
  // desktop-drag-v1: a number the data object carries, by which this process knows it again when another of its windows is handed it
  // (OLE hands over a stand-in). markOf: that number, or 0 for the data object of anybody else and for one without a mark.
  void mark(uint64_t value);
  static uint64_t markOf(IDataObject* data);
  // Whether anybody asked the data object for its list or its data, or began a background copy with it.
  bool used() const;
  // The application delivers what the offering side sent for range `rangeId`.
  void deliver(uint64_t rangeId, uint64_t offset, const std::vector<uint8_t>& bytes);
  // The offering side sent clipboard.item.end with the SHA-256 of the delivered range.
  void finish(uint64_t rangeId, const std::string& sha256);
  // The range failed: reason is a clipboard_* code (clipboard_selected_file_changed, clipboard_offer_expired, ...).
  void fail(uint64_t rangeId, const std::string& reason);
  // The session ended or the permission was withdrawn: every range and later read fails with `reason`.
  void shutdown(const std::string& reason);
  // Counters for tests and the progress notice.
  uint64_t deliveredBytes() const; uint64_t consumedBytes() const;
  // Whether an application is at work on this offer: it waits for data, copies in the background (StartOperation) and was heard of in the
  // last five minutes (a question of Explorer's may be open), or read a part of it within the last ten seconds.
  bool reading() const;
  // When an application last asked for something of it (the epoch: never).
  std::chrono::steady_clock::time_point lastRead() const;
  struct Impl;
 private:
  friend class SourceOffer;
  PullOffer();
  std::shared_ptr<Impl> impl_;
  IDataObject* object_ = nullptr;
};

// Publishes the offer's data object on the clipboard with OleSetClipboard (never OleFlushClipboard: that would
// render every file at once). The calling thread must be an STA initialised with OleInitialize that keeps
// pumping messages for as long as the offer is on the clipboard. `expected` is the clipboard sequence the
// caller saw; a change since then fails with clipboard_changed. Returns the sequence after publishing.
DWORD publishPullOffer(const std::shared_ptr<PullOffer>& offer, std::optional<DWORD> expected);
// Whether this offer's data object is still on the clipboard (OleIsCurrentClipboard); our own content must
// never be sent back to the peer it came from.
bool pullOfferIsCurrent(const std::shared_ptr<PullOffer>& offer);
// The offer this process published last, whichever of its windows and threads that was, while it is still what the clipboard holds.
// OLE answers "is this mine" only for the thread that asks (pullOfferIsCurrent), so this goes by the window that owns the clipboard.
std::shared_ptr<PullOffer> publishedOffer();
// Clears the clipboard if (and only if) this offer's data object is still on it. Returns the clipboard sequence after clearing it
// (the caller marks it as its own change), 0 when the offer was not on the clipboard and nothing was touched.
DWORD withdrawPullOffer(const std::shared_ptr<PullOffer>& offer);
// Whether the content this process last published as a delayed-rendering data object (an offer, a served local tree) is still the
// clipboard. read() refuses to read such content back: asking for its formats would pull the peer's data without a paste.
bool ownDelayedContentIsCurrent();
}
