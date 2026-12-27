// The PC cancels a pull this Host serves (a field case): the worker records the peer's cancel once. The cancel itself
// stays queued behind the pull it stopped; once that pull has ended it is not a second failure of it (no pullFailed record and no
// clipboard.error for an id the relay has already retired). No clipboard is touched: every clipboard access of the worker is a
// stand-in, the copied file is this test's own and the "VM copy" is a fake snapshot.
#include "clipboard_worker.hpp"
#include <sddl.h>
#include <condition_variable>
#include <fstream>
#include <iostream>
using namespace host;
namespace {
void require(bool value, const char* reason) { if (!value) throw std::runtime_error(reason); }
struct Peer {
  std::mutex m; std::condition_variable cv; std::vector<Json> packets, diagnostics;
  void output(const std::string& text) {
    const auto value = JsonParser::parse(text);
    std::lock_guard lock(m);
    if (value.get("type").string() == "clip.diag") diagnostics.push_back(value);
    else if (value.get("type").string() == "clip.packet") packets.push_back(value.get("payload"));
    cv.notify_all();
  }
  template <class P> bool waitFor(P predicate, std::chrono::milliseconds limit = std::chrono::seconds(5)) {
    std::unique_lock lock(m); return cv.wait_for(lock, limit, [&] { return predicate(); });
  }
  size_t count(const char* type, const std::string& id) { size_t n = 0; for (const auto& p : packets) n += p.get("type").string() == type && p.get("requestId").string() == id; return n; }
  size_t stage(uint32_t value) { size_t n = 0; for (const auto& d : diagnostics) n += d.get("stage").number(-1) == double(value); return n; }
};
std::string number(uint64_t value) { return std::to_string(value); }
// The released implementations, as references for the fast paths (same text, byte for byte).
std::string quoteReference(const std::string& text) { std::string out = "\""; for (unsigned char c : text) { if (c == '\\' || c == '"') { out += '\\'; out += char(c); } else if (c < 32) { const char hex[] = "0123456789abcdef"; out += "\\u00"; out += hex[c >> 4]; out += hex[c & 15]; } else out += char(c); } return out + '"'; }
std::string base64Reference(const std::vector<uint8_t>& bytes) {
  if (bytes.empty()) return {};
  DWORD length = 0; CryptBinaryToStringA(bytes.data(), DWORD(bytes.size()), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &length);
  std::string out(length, 0); CryptBinaryToStringA(bytes.data(), DWORD(bytes.size()), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, out.data(), &length); out.resize(length); return out;
}
void encodingChecks() {
  uint32_t seed = 12345; const auto next = [&] { seed = seed * 1664525u + 1013904223u; return uint8_t(seed >> 24); };
  for (size_t size = 0; size <= 300; ++size) {
    std::vector<uint8_t> bytes(size); for (auto& b : bytes) b = next();
    const auto text = clipboardBase64(bytes); require(text == base64Reference(bytes), "fast base64 differs from CryptBinaryToStringA");
    if (size) require(clipboardChunk(text, 512) == bytes, "fast base64 decode does not round-trip");
  }
  std::vector<uint8_t> chunk(clip::formatsChunkBytes); for (auto& b : chunk) b = next();
  require(clipboardBase64(chunk) == base64Reference(chunk) && clipboardChunk(clipboardBase64(chunk), clip::formatsChunkBytes) == chunk, "a whole chunk");
  for (const char* bad : {"QR==", "QQ=A", "Q===", "QUJ", "QU J", "QUJD\n", "QUJ*", "=QUJ"}) {
    bool refused = false; try { clipboardChunk(bad, 512); } catch (...) { refused = true; } require(refused, "a noncanonical or malformed base64 text was accepted");
  }
  std::string every; for (int c = 0; c < 256; ++c) every += char(c); every += "plain run \"quoted\" back\\slash";
  require(jsonQuote(every) == quoteReference(every) && jsonQuote("") == "\"\"" && jsonQuote("abc") == "\"abc\"", "fast jsonQuote differs");
  const auto parsed = JsonParser::parse("{\"a\":" + jsonQuote(every) + ",\"b\":\"x\\u00e9\\ud83d\\ude00y\",\"c\":\"\"}");
  require(parsed.get("a").string() == every && parsed.get("b").string() == "x\xc3\xa9\xf0\x9f\x98\x80y" && parsed.get("c").string().empty(), "JSON string round trip");
  bool refused = false; try { JsonParser::parse(std::string("{\"a\":\"x") + char(10) + "\"}"); } catch (...) { refused = true; } require(refused, "a raw control character in a JSON string was accepted");
}
// The plain decoder (decode, then re-encode and compare), the reference for the canonical-bits check.
std::vector<uint8_t> chunkReference(const std::string& text, size_t maxBytes) {
  if (text.empty() || text.size() > (maxBytes + 2) / 3 * 4 || text.size() % 4) throw std::runtime_error("size");
  static const auto values = [] { std::array<int8_t, 256> v{}; v.fill(-1); const char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"; for (int i = 0; i < 64; ++i) v[uint8_t(table[i])] = int8_t(i); return v; }();
  const size_t pad = text.back() != '=' ? 0 : text[text.size() - 2] == '=' ? 2 : 1; const size_t length = text.size() / 4 * 3 - pad;
  if (!length || length > maxBytes) throw std::runtime_error("size");
  std::vector<uint8_t> out(length); size_t to = 0;
  for (size_t at = 0; at < text.size(); at += 4) {
    const bool last = at + 4 == text.size(); int8_t q[4];
    for (int i = 0; i < 4; ++i) { const char c = text[at + i]; q[i] = last && c == '=' && i >= 4 - int(pad) ? 0 : values[uint8_t(c)]; if (q[i] < 0) throw std::runtime_error("noncanonical"); }
    const uint32_t v = (uint32_t(q[0]) << 18) | (uint32_t(q[1]) << 12) | (uint32_t(q[2]) << 6) | uint32_t(q[3]);
    out[to++] = uint8_t(v >> 16); if (to < length) out[to++] = uint8_t(v >> 8); if (to < length) out[to++] = uint8_t(v);
  }
  if (clipboardBase64(out) != text) throw std::runtime_error("noncanonical"); return out;
}
// The fast paths of a chunk's hops give exactly what the reference gives: the decoder accepts and refuses the same
// texts, jsonQuote and JsonParser agree with the byte-by-byte reference on special characters at every position of a 16-byte block.
void fastPathChecks() {
  uint32_t seed = 777; const auto next = [&] { seed = seed * 1664525u + 1013904223u; return seed >> 8; };
  const std::string alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=*-_ \n\x80";
  size_t accepted = 0, refused = 0;
  for (int round = 0; round < 20000; ++round) {
    std::vector<uint8_t> bytes(1 + next() % 200); for (auto& b : bytes) b = uint8_t(next());
    std::string text = clipboardBase64(bytes);
    if (round % 2) for (int edits = 1 + int(next() % 2); edits; --edits) text[next() % text.size()] = alphabet[next() % alphabet.size()];
    std::optional<std::vector<uint8_t>> fast, reference;
    try { fast = clipboardChunk(text, 512); } catch (...) {}
    try { reference = chunkReference(text, 512); } catch (...) {}
    require(fast == reference, "the fast base64 decoder disagrees with the released one");
    (fast ? accepted : refused)++;
  }
  std::cout << "{\"decoderFuzz\":{\"accepted\":" << accepted << ",\"refused\":" << refused << "}}\n";
  require(accepted > 8000 && refused > 500, "the decoder fuzz did not cover both outcomes");
  for (int round = 0; round < 3000; ++round) {
    std::string text(next() % 100, 'a'); for (auto& c : text) c = char('a' + next() % 26);
    for (int specials = int(next() % 4); specials; --specials) if (!text.empty()) { const char choices[] = {'"', '\\', '\n', '\x01', '\x1f', ' ', '\x7f', '\x80', '\xff'}; text[next() % text.size()] = choices[next() % sizeof(choices)]; }
    require(jsonQuote(text) == quoteReference(text), "the fast jsonQuote differs from the byte-by-byte one");
    require(JsonParser::parse("{\"v\":" + jsonQuote(text) + "}").get("v").string() == text, "a quoted text does not parse back");
  }
}
// The read-ahead of a served file: one open per block of chunks, the same bytes and hash, and a file changed after a
// block was read is still reported (at the next block, or at the digest).
void readAheadChecks(const std::filesystem::path& root) {
  const auto file = root / L"src" / L"ahead.bin";
  const size_t block = 22 * clip::formatsChunkBytes, size = 2 * block + 12345;
  std::vector<uint8_t> content(size); for (size_t i = 0; i < size; ++i) content[i] = uint8_t(i * 97 % 251);
  const auto write = [&](const std::vector<uint8_t>& bytes) { std::ofstream out(file, std::ios::binary | std::ios::trunc); out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size())); };
  write(content);
  const auto offer = clip::SourceOffer::capture("ahead", {file}, clip::Bounds{});
  {
    auto reader = offer->open(0, 0); std::vector<uint8_t> got;
    while (reader->position() < reader->size()) { const auto piece = reader->next(clip::formatsChunkBytes); got.insert(got.end(), piece.begin(), piece.end()); }
    require(got == content && reader->digest() == clipboardDigest(content), "read-ahead changed the served bytes or their hash");
    auto resumed = offer->open(0, block + 7); const auto tail = resumed->next(clip::formatsChunkBytes);
    require(std::equal(tail.begin(), tail.end(), content.begin() + std::ptrdiff_t(block + 7)), "a pull from an offset served other bytes");
  }
  const auto changed = [&](size_t chunksBefore) {
    write(content); const auto fresh = clip::SourceOffer::capture("changed", {file}, clip::Bounds{});
    auto reader = fresh->open(0, 0); for (size_t i = 0; i < chunksBefore; ++i) (void)reader->next(clip::formatsChunkBytes);
    auto edited = content; edited[size - 1] ^= 1; write(edited);
    FILETIME later{}; GetSystemTimeAsFileTime(&later); ULARGE_INTEGER t{}; t.LowPart = later.dwLowDateTime; t.HighPart = later.dwHighDateTime; t.QuadPart += 50000000; later.dwLowDateTime = t.LowPart; later.dwHighDateTime = t.HighPart;
    const HANDLE h = CreateFileW(file.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr); SetFileTime(h, nullptr, nullptr, &later); CloseHandle(h);
    std::string reason;
    try { while (reader->position() < reader->size()) (void)reader->next(clip::formatsChunkBytes); (void)reader->digest(); } catch (const std::exception& failure) { reason = failure.what(); }
    return reason;
  };
  require(changed(1) == "clipboard_selected_file_changed", "a file changed inside the first block was not reported");
  require(changed(23) == "clipboard_selected_file_changed", "a file changed inside a later block was not reported");
}
std::string readyJson(const std::string& session, bool queue) {
  return "{\"type\":\"clipboard.ready\",\"sessionId\":\"" + session + "\",\"protocol\":\"clipboard-v1\",\"clipboardSync\":true,"
         "\"clipboardPolicy\":{\"textToRemote\":true,\"filesToRemote\":true,\"textToLocal\":true,\"filesToLocal\":true},\"limits\":{"
         "\"scaleProfile\":1,\"limitsProfile\":2,\"formatsProfile\":2,\"pullProfile\":1,\"maxOffers\":" + number(clip::maxLiveOffers) +
         ",\"chunkBytes\":" + number(clip::formatsChunkBytes) + ",\"windowUnits\":" + number(clip::SendWindow::defaultUnits) + ",\"windowBytes\":" + number(clip::SendWindow::defaultBytes) +
         ",\"maxFiles\":" + number(clip::maxEntries) + ",\"maxFileBytes\":" + number(clip::scaleBytes) + ",\"maxTotalBytes\":" + number(clip::scaleBytes) +
         ",\"maxTextBytes\":" + number(clip::maxTextBytes) + ",\"maxTextUnits\":" + number(clip::maxTextUnits) + ",\"maxEntries\":" + number(clip::maxEntries) +
         ",\"maxDepth\":" + number(clip::maxDepth) + ",\"maxPathChars\":" + number(clip::maxPathChars) + ",\"maxRichBytes\":" + number(clip::maxRichBytes) +
         ",\"onPasteProfile\":1,\"pushTextBytes\":" + number(clip::pushTextBytes) + ",\"pushImageBytes\":" + number(clip::pushImageBytes) + "}" +
         (queue ? ",\"clipboardPullQueue\":\"pull-queue-4-v1\"" : "") + "}";
}
ClipboardWorkerAccess standIn(const std::filesystem::path& file) {
  ClipboardWorkerAccess access;
  const auto refuse = [](const char* what) { return std::runtime_error(std::string("the test must not touch the clipboard: ") + what); };
  access.read = [refuse](HWND, bool, bool) -> clip::Snapshot { throw refuse("read"); };
  access.putText = [refuse](HWND, const std::wstring&, std::optional<DWORD>) -> DWORD { throw refuse("putText"); };
  access.putFiles = [refuse](HWND, const std::vector<std::filesystem::path>&, std::optional<DWORD>) -> DWORD { throw refuse("putFiles"); };
  access.publishOffer = [refuse](const std::shared_ptr<clip::PullOffer>&, std::optional<DWORD>) -> DWORD { throw refuse("publishOffer"); };
  access.offerCurrent = [](const std::shared_ptr<clip::PullOffer>&) { return false; };
  access.withdrawOffer = [](const std::shared_ptr<clip::PullOffer>&) -> DWORD { return 0; };
  access.formats = [] { return uint32_t(1); };
  access.watch.add = [](HWND) { return true; }; access.watch.remove = [](HWND) {};
  access.watch.sequence = [] { return DWORD(7); }; access.watch.owner = []() -> HWND { return nullptr; };
  access.readFormats = [file](HWND, const clip::ReadOptions&) { clip::Snapshot snapshot; snapshot.sequence = 7; snapshot.files = {file}; return snapshot; };
  return access;
}
// A pair that asks for the list of a copy when something pastes it (manifest-on-paste-v1).
std::string deferredReady(const std::string& session) { auto text = readyJson(session, false); return text.insert(text.size() - 1, ",\"clipboardDeferred\":\"manifest-on-paste-v1\""); }
// The permissions of a file or a folder of this test, in SDDL. Closed: nobody reads its data, or lists it.
constexpr const wchar_t *closedToAll = L"D:P(D;;0x1;;;WD)(A;;FA;;;WD)", *openToAll = L"D:P(A;;FA;;;WD)";
bool permissions(const std::filesystem::path& path, const wchar_t* text) {
  PSECURITY_DESCRIPTOR descriptor = nullptr; if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(text, SDDL_REVISION_1, &descriptor, nullptr)) return false;
  const BOOL set = SetFileSecurityW(path.c_str(), DACL_SECURITY_INFORMATION, descriptor); LocalFree(descriptor); return set != FALSE;
}
const std::string copyId = "0123456789abcdef0123456789abcdef-0000000000000001";
// A copy that cannot be walked (it has gone, nobody may list it, there is nothing in it that can be moved) is announced like any other: refused
// at the copy, it left an older one on the PC to be pasted in its place. The paste is told why.
void unreadableCopyChecks(const std::filesystem::path& root) {
  const auto closed = root / L"src" / L"closed"; std::filesystem::create_directories(closed); require(permissions(closed, closedToAll), "unreadable: the closed folder");
  struct Reopen { std::filesystem::path path; ~Reopen() { permissions(path, openToAll); } } reopen{closed};
  const std::pair<std::filesystem::path, const char*> copies[] = {{root / L"src" / L"not there.txt", "clipboard_file_unavailable"}, {closed, "clipboard_file_locked"}, {root.root_path(), "unsupported_clipboard_format"}};
  for (const auto& [copied, reason] : copies) {
    Peer peer;
    ClipboardWorker worker("qa-unreadable", [&](const std::string& text) { peer.output(text); }, [] { return true; }, root / L"transfers-unreadable", standIn(copied));
    const auto send = [&](const std::string& json) { worker.message(JsonParser::parse(json)); };
    const auto last = [&](const char* type, const std::string& id) { Json found; for (const auto& p : peer.packets) if (p.get("type").string() == type && p.get("requestId").string() == id) found = p; return found; };
    send(deferredReady("qa-unreadable")); send("{\"type\":\"clipboard.read\",\"requestId\":\"" + copyId + "\"}");
    require(peer.waitFor([&] { return peer.count("clipboard.offer", copyId) == 1; }), "unreadable: the copy was not announced");
    { std::lock_guard lock(peer.m); require(last("clipboard.offer", copyId).get("deferred").boolean() && !peer.count("clipboard.error", copyId), "unreadable: the copy was not announced without its list"); }
    send("{\"type\":\"clipboard.complete\",\"requestId\":\"" + copyId + "\"}"); send("{\"type\":\"clipboard.manifest\",\"requestId\":\"pullc-1\",\"offerId\":\"" + copyId + "\"}");
    require(peer.waitFor([&] { return peer.count("clipboard.error", "pullc-1") == 1; }), "unreadable: the paste was not answered");
    { std::lock_guard lock(peer.m); require(last("clipboard.error", "pullc-1").get("reason").string() == reason, "unreadable: the paste was told another reason"); }
    worker.stop();
  }
  std::cout << "{\"unreadableCopyChecks\":" << std::size(copies) << "}\n";
}
// The worker of an administrator reads what the person copied with the person's token, and only with it: here the copied file is open only
// while the scope is on. For a pair that pastes on demand, whose list is walked at the copy or at the paste, and for one that is sent its files.
void personTokenChecks(const std::filesystem::path& root) {
  const auto file = root / L"src" / L"person.bin"; { std::ofstream out(file, std::ios::binary); out << "the person's file"; }
  const std::vector<uint8_t> content{'t', 'h', 'e', ' ', 'p', 'e', 'r', 's', 'o', 'n', '\'', 's', ' ', 'f', 'i', 'l', 'e'};
  // The scope of one thread may meet another's: the file is closed when the last one is taken off.
  std::mutex mutex; int on = 0, entered = 0;
  clip::setSelectionScopeForTesting([&] { std::lock_guard lock(mutex); if (!on++) permissions(file, openToAll); ++entered; return true; }, [&] { std::lock_guard lock(mutex); if (!--on) permissions(file, closedToAll); });
  struct Unset { std::filesystem::path path; ~Unset() { clip::setSelectionScopeForTesting({}, {}); permissions(path, openToAll); } } unset{file};
  require(permissions(file, closedToAll) && !std::ifstream(file, std::ios::binary).is_open(), "person: the file is open without the token");
  for (const std::string kind : {"pasted", "pushed"}) {
    Peer peer;
    ClipboardWorker worker("qa-person", [&](const std::string& text) { peer.output(text); }, [] { return true; }, root / L"transfers-person", standIn(file));
    const auto send = [&](const std::string& json) { worker.message(JsonParser::parse(json)); };
    auto ready = deferredReady("qa-person");
    if (kind == "pushed") ready = ready.substr(0, ready.find("\"limits\":")) + "\"limits\":{\"limitsProfile\":2,\"formatsProfile\":2,\"chunkBytes\":" + number(clip::formatsChunkBytes) + ",\"windowUnits\":" + number(clip::SendWindow::defaultUnits) +
        ",\"windowBytes\":" + number(clip::SendWindow::defaultBytes) + ",\"maxFiles\":" + number(clip::maxFiles) + ",\"maxFileBytes\":" + number(clip::maxFileBytes) + ",\"maxTotalBytes\":" + number(clip::maxTotalBytes) +
        ",\"maxTextBytes\":" + number(clip::maxTextBytes) + ",\"maxTextUnits\":" + number(clip::maxTextUnits) + ",\"maxEntries\":10000}}";
    send(ready); send("{\"type\":\"clipboard.read\",\"requestId\":\"" + copyId + "\"}");
    std::string id = copyId;
    if (kind == "pasted") {
      require(peer.waitFor([&] { return peer.count("clipboard.entries", copyId) == 1; }), "person: the copy was not offered with its list");
      id = "pullc-1"; send("{\"type\":\"clipboard.complete\",\"requestId\":\"" + copyId + "\"}"); send("{\"type\":\"clipboard.pull\",\"requestId\":\"pullc-1\",\"offerId\":\"" + copyId + "\",\"index\":0,\"offset\":0}");
    }
    require(peer.waitFor([&] { return peer.count("clipboard.chunk", id) == 1; }), "person: the file was not sent");
    { std::lock_guard lock(peer.m); for (const auto& p : peer.packets) if (p.get("type").string() == "clipboard.chunk") require(clipboardChunk(p.get("data").string(), clip::formatsChunkBytes) == content, "person: other bytes were sent"); }
    worker.stop(); std::lock_guard lock(mutex); require(!on && entered && !std::ifstream(file, std::ios::binary).is_open(), "person: the token stayed on"); entered = 0;
  }
  std::cout << "{\"personTokenChecks\":2}\n";
}
// Hold the listener registration open. Windows has not installed it yet, so
// a new copy here has no WM_CLIPBOARDUPDATE to deliver. Only metadata is used.
void watchStartChecks(const std::filesystem::path& root) {
  enum class Case { copy, unchanged, self, denied, disable, closed, unavailable, multiple, reconnect, intent };
  for (const auto kind : {Case::copy, Case::unchanged, Case::self, Case::denied,
                          Case::disable, Case::closed, Case::unavailable, Case::multiple, Case::reconnect, Case::intent}) {
    Peer peer;
    auto access = standIn(root / L"unused");
    std::atomic<DWORD> sequence{kind == Case::unavailable ? 0u : 71u};
    std::atomic<HWND> window{nullptr};
    std::atomic<bool> allowed{true};
    bool release = false;
    unsigned registrations = 0;
    std::atomic<unsigned> reads{0};
    access.readFormats = [&](HWND, const clip::ReadOptions&) -> clip::Snapshot {
      ++reads; throw std::runtime_error("watch must not read clipboard data");
    };
    access.watch.sequence = [&] { return sequence.load(); };
    access.watch.owner = [&]() -> HWND { return kind == Case::self ? window.load() : nullptr; };
    access.watch.add = [&](HWND w) {
      std::unique_lock lock(peer.m);
      window = w; ++registrations;
      peer.cv.notify_all();
      return peer.cv.wait_for(lock, std::chrono::seconds(5), [&] { return release; });
    };
    ClipboardWorker worker("qa-start", [&](const std::string& text) { peer.output(text); },
                           [&] { return allowed.load(); }, root / L"watch-start", access);
    const auto send = [&](const std::string& json) { worker.message(JsonParser::parse(json), 1); };
    const std::string enable = R"({"type":"clipboard.watch","sessionId":"qa-start","enabled":true})";
    const auto ready = readyJson("qa-start", false);
    if (kind == Case::intent) {
      send(ready.substr(0, ready.size() - 1) + R"(,"clipboardSettled":"text-image-250-v1","clipboardIntent":"text-image-pending-v1"})");
      send(R"({"type":"clipboard.watch","sessionId":"qa-start","enabled":true,"watchEpoch":9})");
    } else {
      send(ready);
      send(enable);
    }
    require(peer.waitFor([&] { return window.load() != nullptr; }), "listener did not start");
    if (kind != Case::unchanged) sequence = 72;
    if (kind == Case::multiple) sequence = 73;
    if (kind == Case::denied) allowed = false;
    if (kind == Case::disable) send(R"({"type":"clipboard.watch","sessionId":"qa-start","enabled":false})");
    if (kind == Case::closed || kind == Case::reconnect) send(R"({"type":"clipboard.channel.closed"})");
    if (kind == Case::reconnect) {
      worker.message(JsonParser::parse(ready), 2);
      worker.message(JsonParser::parse(enable), 2);
    }
    { std::lock_guard lock(peer.m); release = true; }
    peer.cv.notify_all();
    if (kind == Case::reconnect)
      require(peer.waitFor([&] { return registrations == 2; }), "the new pair did not register");
    const bool expected = kind == Case::copy || kind == Case::multiple || kind == Case::intent;
    const auto count = [&] { return peer.count("clipboard.changed", ""); };
    if (expected) {
      require(peer.waitFor([&] { return count() == 1; }), "a copy during listener registration was lost");
      require(PostMessageW(window.load(), WM_CLIPBOARDUPDATE, 0, 0) != FALSE, "post duplicate change");
    }
    require(!peer.waitFor([&] { return count() > size_t(expected); }, std::chrono::milliseconds(400)),
            "duplicated or unauthorized watch announcement");
    worker.stop();
    require(reads == 0, "registration read the clipboard");
    require(peer.count("clipboard.intent", "") == size_t(kind == Case::intent), "unexpected intent count");
    for (const auto& packet : peer.packets) {
      const auto type = packet.get("type").string();
      if (kind == Case::intent) require(packet.get("watchEpoch").number(-1) == 9, "stale watch epoch");
      require(expected && (type == "clipboard.changed" || type == "clipboard.intent") &&
              packet.get("sequence").number(-1) == double(sequence.load()), "unexpected watch packet");
    }
  }
  std::cout << "{\"watchStartChecks\":10,\"clipboardTouched\":false}\n";
}
// The desktop away while the watch is wanted (a UAC prompt, Ctrl+Alt+Del, the lock screen): the listener closes
// and comes back with the desktop. A copy made before it is back is announced then, and later copies as before.
// It used to stay closed until the client asked again, so a copy in the desktop after a UAC prompt never reached
// the PC. Only metadata is used.
void desktopAwayChecks(const std::filesystem::path& root) {
  Peer peer;
  auto access = standIn(root / L"unused");
  std::atomic<DWORD> sequence{71};
  std::atomic<HWND> window{nullptr};
  std::atomic<bool> allowed{true};
  std::atomic<unsigned> registrations{0}, removals{0}, reads{0};
  access.readFormats = [&](HWND, const clip::ReadOptions&) -> clip::Snapshot { ++reads; throw std::runtime_error("watch must not read clipboard data"); };
  access.watch.sequence = [&] { return sequence.load(); };
  access.watch.owner = []() -> HWND { return nullptr; };
  access.watch.add = [&](HWND w) { std::lock_guard lock(peer.m); window = w; ++registrations; peer.cv.notify_all(); return true; };
  access.watch.remove = [&](HWND) { std::lock_guard lock(peer.m); ++removals; peer.cv.notify_all(); };
  ClipboardWorker worker("qa-away", [&](const std::string& text) { peer.output(text); }, [&] { return allowed.load(); }, root / L"watch-away", access);
  const auto send = [&](const std::string& json) { worker.message(JsonParser::parse(json), 1); };
  const auto changed = [&](double value) { size_t n = 0; for (const auto& p : peer.packets) n += p.get("type").string() == "clipboard.changed" && p.get("sequence").number(-1) == value; return n; };
  send(readyJson("qa-away", false));
  send(R"({"type":"clipboard.watch","sessionId":"qa-away","enabled":true})");
  require(peer.waitFor([&] { return registrations == 1; }), "away: the listener did not start");
  allowed = false;
  require(peer.waitFor([&] { return removals >= 1; }), "away: the listener stayed open on another desktop");
  // The desktop is back, and the user copies before the listener is.
  sequence = 72; allowed = true;
  require(peer.waitFor([&] { return registrations == 2; }, std::chrono::seconds(3)), "away: the listener did not come back with the desktop");
  require(peer.waitFor([&] { return changed(72) == 1; }), "away: a copy made before the listener came back was not announced");
  sequence = 73; require(PostMessageW(window.load(), WM_CLIPBOARDUPDATE, 0, 0) != FALSE, "away: post a change");
  require(peer.waitFor([&] { return changed(73) == 1; }), "away: a copy after the desktop came back was not announced");
  require(!peer.waitFor([&] { return peer.count("clipboard.changed", "") > 2; }, std::chrono::milliseconds(300)), "away: a change was announced twice");
  worker.stop();
  require(reads == 0, "away: the watch read the clipboard");
  std::cout << "{\"desktopAwayChecks\":1,\"clipboardTouched\":false}\n";
}
// The desktop goes away at the moment the listener's own check runs (the listener registering, a change being re-read), not at the worker's
// check before it: the sequence the listener saw last is still the baseline when the desktop is back, so a copy made meanwhile is announced.
// Both used to lose it; the first is what made the check above fail now and then (its registration wakes the test, which takes the desktop).
void desktopAwayRaceChecks(const std::filesystem::path& root) {
  for (const bool registering : {true, false}) {
    Peer peer;
    auto access = standIn(root / L"unused");
    std::atomic<DWORD> sequence{71};
    std::atomic<HWND> window{nullptr};
    std::atomic<bool> allowed{true}, armOnFormats{false};
    std::atomic<int> flipAfterReads{0};
    std::atomic<unsigned> registrations{0}, removals{0}, readsSinceAdd{0};
    // Registering: the desktop is gone by the time the listener checks its baseline, twice (the second time with a copy made meanwhile,
    // whose older baseline must outlive the second registration).
    access.watch.add = [&](HWND w) { std::lock_guard lock(peer.m); window = w; readsSinceAdd = 0; if (++registrations <= 2 && registering) allowed = false; peer.cv.notify_all(); return true; };
    access.watch.remove = [&](HWND) { std::lock_guard lock(peer.m); ++removals; peer.cv.notify_all(); };
    // A change: once the copy is seen, the second sequence read after it (the re-read before it is announced) finds a newer copy and the desktop gone.
    access.formats = [&] { if (armOnFormats.exchange(false)) flipAfterReads = 2; return uint32_t(1); };
    access.watch.sequence = [&] {
      if (flipAfterReads.load() > 0 && --flipAfterReads == 0) { sequence = 74; allowed = false; }
      std::lock_guard lock(peer.m); ++readsSinceAdd; peer.cv.notify_all(); return sequence.load();
    };
    ClipboardWorker worker("qa-away-race", [&](const std::string& text) { peer.output(text); }, [&] { return allowed.load(); }, root / (registering ? L"watch-race-register" : L"watch-race-change"), access);
    const auto send = [&](const std::string& json) { worker.message(JsonParser::parse(json), 1); };
    const auto changed = [&](double value) { size_t n = 0; for (const auto& p : peer.packets) n += p.get("type").string() == "clipboard.changed" && p.get("sequence").number(-1) == value; return n; };
    send(readyJson("qa-away-race", false));
    send(R"({"type":"clipboard.watch","sessionId":"qa-away-race","enabled":true})");
    require(peer.waitFor([&] { return registrations == 1; }), "away race: the listener did not start");
    DWORD expected = 72;
    if (registering) {
      require(peer.waitFor([&] { return removals >= 1; }), "away race: the listener stayed open on another desktop");
      sequence = 72; allowed = true;
      require(peer.waitFor([&] { return registrations == 2 && removals >= 2; }, std::chrono::seconds(3)), "away race: the listener did not try again with the desktop");
    } else {
      // The copy comes after the listener has taken its baseline (the read after registering), not into it.
      require(peer.waitFor([&] { return readsSinceAdd >= 1; }), "away race: the listener took no baseline");
      expected = 74;
      armOnFormats = true; sequence = 73; require(PostMessageW(window.load(), WM_CLIPBOARDUPDATE, 0, 0) != FALSE, "away race: post a change");
      require(peer.waitFor([&] { return removals >= 1; }), "away race: the listener stayed open after the desktop went away during a change");
    }
    allowed = true;
    require(peer.waitFor([&] { return registrations == (registering ? 3u : 2u); }, std::chrono::seconds(3)), "away race: the listener did not come back with the desktop");
    require(peer.waitFor([&] { return changed(expected) == 1; }), registering ? "away race: a copy made while the desktop went away during registration was not announced" : "away race: a copy made while the desktop went away during a change was not announced");
    require(!peer.waitFor([&] { return peer.count("clipboard.changed", "") > 1; }, std::chrono::milliseconds(300)), "away race: a change was announced twice");
    worker.stop();
  }
  std::cout << "{\"desktopAwayRaceChecks\":2}\n";
}
// The relay's pull queue: four pulls of the PC at once, served in order with a 4 MiB window; one the PC cancels before its turn is skipped.
void pullQueueChecks(const std::filesystem::path& root) {
  const auto file = root / L"src" / L"queued.bin";
  { std::vector<char> bytes(6 * 1024 * 1024); for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = char(i * 7 % 253); std::ofstream out(file, std::ios::binary); out.write(bytes.data(), std::streamsize(bytes.size())); }
  Peer peer;
  ClipboardWorker worker("qa-pull-queue", [&](const std::string& text) { peer.output(text); }, [] { return true; }, root / L"transfers-queue", standIn(file));
  const auto send = [&](const std::string& json) { worker.message(JsonParser::parse(json)); };
  send(readyJson("qa-pull-queue", true));
  const std::string read = "0123456789abcdef0123456789abcdef-0000000000000001";
  send("{\"type\":\"clipboard.read\",\"requestId\":\"" + read + "\"}");
  require(peer.waitFor([&] { return peer.count("clipboard.entries", read) == 1; }), "queue: the copy was not offered");
  send("{\"type\":\"clipboard.complete\",\"requestId\":\"" + read + "\"}");
  const auto pull = [&](const char* id) { send(std::string("{\"type\":\"clipboard.pull\",\"requestId\":\"") + id + "\",\"offerId\":\"" + read + "\",\"index\":0,\"offset\":0}"); };
  pull("pullc-1"); pull("pullc-2");
  // 4 MiB cross without an acknowledgement (91 chunks; a released pair stops at 22).
  require(peer.waitFor([&] { return peer.count("clipboard.chunk", "pullc-1") >= 80; }), "queue: the pull's window is not 4 MiB");
  // The PC no longer wants the second file, which waits behind the first; then it ends the first.
  send("{\"type\":\"clipboard.cancel\",\"requestId\":\"pullc-2\"}");
  send("{\"type\":\"clipboard.cancel\",\"requestId\":\"pullc-1\"}");
  require(peer.waitFor([&] { return peer.stage(ClipboardDiagnostic::peerCancelled) == 1; }), "queue: the first pull did not end");
  pull("pullc-3");
  require(peer.waitFor([&] { return peer.count("clipboard.chunk", "pullc-3") >= 1; }), "queue: the next pull was not served");
  {
    std::lock_guard lock(peer.m);
    require(peer.count("clipboard.chunk", "pullc-2") == 0 && peer.count("clipboard.item.end", "pullc-2") == 0, "queue: a pull the PC cancelled before its turn was served");
    require(peer.count("clipboard.error", "pullc-2") == 0 && peer.stage(ClipboardDiagnostic::pullFailed) == 0, "queue: a skipped pull was reported");
  }
  send("{\"type\":\"clipboard.cancel\",\"requestId\":\"pullc-3\"}");
  require(peer.waitFor([&] { return peer.stage(ClipboardDiagnostic::peerCancelled) == 2; }), "queue: the third pull did not end");
  worker.stop();
  // The item end of a queued pull needs a free unit of its 128-unit window, not of a 32-unit one (with that a file of 32 or more
  // chunks waits for acknowledgements before its end, a stall at the end of every file).
  const auto forty = root / L"src" / L"forty.bin";
  { std::vector<char> bytes(40 * clip::formatsChunkBytes, 'x'); std::ofstream out(forty, std::ios::binary); out.write(bytes.data(), std::streamsize(bytes.size())); }
  Peer endPeer;
  ClipboardWorker endWorker("qa-pull-end", [&](const std::string& text) { endPeer.output(text); }, [] { return true; }, root / L"transfers-end", standIn(forty));
  const auto sendEnd = [&](const std::string& json) { endWorker.message(JsonParser::parse(json)); };
  sendEnd(readyJson("qa-pull-end", true));
  sendEnd("{\"type\":\"clipboard.read\",\"requestId\":\"" + read + "\"}");
  require(endPeer.waitFor([&] { return endPeer.count("clipboard.entries", read) == 1; }), "end: the copy was not offered");
  sendEnd("{\"type\":\"clipboard.complete\",\"requestId\":\"" + read + "\"}");
  sendEnd("{\"type\":\"clipboard.pull\",\"requestId\":\"pullc-1\",\"offerId\":\"" + read + "\",\"index\":0,\"offset\":0}");
  require(endPeer.waitFor([&] { return endPeer.count("clipboard.item.end", "pullc-1") == 1; }), "end: a 40-chunk queued pull waited for acknowledgements before its item end");
  endWorker.stop();
}
// A large file on its way to the PC holds up nothing else: a text copied on the PC arrives, a newer copy of the desktop is read, both while
// the file waits for its acknowledgements; then the file goes on to its end, whole. What ends the channel ends the file with it.
void servingLaneChecks(const std::filesystem::path& root) {
  const auto file = root / L"src" / L"lane.bin", second = root / L"src" / L"newer.bin";
  std::vector<uint8_t> content(12 * 1024 * 1024); for (size_t i = 0; i < content.size(); ++i) content[i] = uint8_t(i * 13 % 239);
  const std::vector<uint8_t> newer(5000, uint8_t('n'));
  for (const auto& [path, bytes] : std::vector<std::pair<std::filesystem::path, const std::vector<uint8_t>*>>{{file, &content}, {second, &newer}}) { std::ofstream out(path, std::ios::binary); out.write(reinterpret_cast<const char*>(bytes->data()), std::streamsize(bytes->size())); }
  Peer peer;
  std::atomic<DWORD> sequence{7}; std::mutex shared; std::wstring text;
  auto access = standIn(file);
  access.watch.sequence = [&] { return sequence.load(); };
  access.readFormats = [&](HWND, const clip::ReadOptions&) { clip::Snapshot snapshot; snapshot.sequence = sequence; snapshot.files = {sequence == 7 ? file : second}; return snapshot; };
  access.putText = [&](HWND, const std::wstring& value, std::optional<DWORD>) -> DWORD { std::lock_guard lock(shared); text = value; return sequence = 20; };
  ClipboardWorker worker("qa-lane", [&](const std::string& out) { peer.output(out); }, [] { return true; }, root / L"transfers-lane", access);
  const auto send = [&](const std::string& json) { worker.message(JsonParser::parse(json), 1); };
  const std::string prefix = "0123456789abcdef0123456789abcdef-", first = prefix + "0000000000000001", copied = prefix + "0000000000000002", later = prefix + "0000000000000003";
  const auto offered = [&](const std::string& id) {
    send("{\"type\":\"clipboard.read\",\"requestId\":\"" + id + "\"}");
    require(peer.waitFor([&] { return peer.count("clipboard.entries", id) == 1; }), "lane: the copy was not offered");
    send("{\"type\":\"clipboard.complete\",\"requestId\":\"" + id + "\"}");
  };
  const auto pull = [&](const char* id, const std::string& offer) { send(std::string("{\"type\":\"clipboard.pull\",\"requestId\":\"") + id + "\",\"offerId\":\"" + offer + "\",\"index\":0,\"offset\":0}"); };
  send(readyJson("qa-lane", true));
  offered(first);
  pull("pullc-1", first);
  require(peer.waitFor([&] { return peer.count("clipboard.chunk", "pullc-1") >= 80; }), "lane: the large file was not served");
  require(!peer.waitFor([&] { return peer.count("clipboard.item.end", "pullc-1") == 1; }, std::chrono::milliseconds(200)), "lane: the file did not wait for its acknowledgements");
  // The PC copies a text.
  const std::vector<uint8_t> hello{'h', 'e', 'l', 'l', 'o'};
  send("{\"type\":\"clipboard.begin\",\"requestId\":\"" + copied + "\",\"format\":\"text\",\"size\":5}");
  send("{\"type\":\"clipboard.chunk\",\"requestId\":\"" + copied + "\",\"index\":0,\"offset\":0,\"data\":\"" + clipboardBase64(hello) + "\"}");
  send("{\"type\":\"clipboard.item.end\",\"requestId\":\"" + copied + "\",\"index\":0,\"sha256\":\"" + clipboardDigest(hello) + "\"}");
  send("{\"type\":\"clipboard.commit\",\"requestId\":\"" + copied + "\"}");
  require(peer.waitFor([&] { return peer.count("clipboard.applied", copied) == 1; }, std::chrono::seconds(3)), "lane: a text copied on the PC waited for the large file");
  { std::lock_guard lock(shared); require(text == L"hello", "lane: another text arrived"); }
  send("{\"type\":\"clipboard.complete\",\"requestId\":\"" + copied + "\"}");
  // Then something new is copied in the desktop: the paste under way keeps its own copy.
  sequence = 21;
  offered(later);
  require(peer.count("clipboard.error", "pullc-1") == 0, "lane: a newer copy ended the paste under way");
  // A second file asked for waits its turn, one after another.
  pull("pullc-2", later);
  require(!peer.waitFor([&] { return peer.count("clipboard.chunk", "pullc-2") > 0; }, std::chrono::milliseconds(200)), "lane: files were not served in the order asked for");
  // The acknowledgements come: the file goes on and is the one that was copied.
  std::vector<uint8_t> got; size_t taken = 0; std::string digest;
  while (digest.empty()) {
    std::vector<Json> fresh;
    require(peer.waitFor([&] { for (; taken < peer.packets.size(); ++taken) if (peer.packets[taken].get("requestId").string() == "pullc-1") fresh.push_back(peer.packets[taken]); return !fresh.empty(); }), "lane: the large file did not go on");
    for (const auto& p : fresh) {
      require(p.get("type").string() != "clipboard.error", "lane: the large file failed");
      if (p.get("type").string() == "clipboard.item.end") { digest = p.get("sha256").string(); break; }
      const auto chunk = clipboardChunk(p.get("data").string(), clip::formatsChunkBytes); require(p.get("offset").number(-1) == double(got.size()), "lane: a chunk is out of order");
      got.insert(got.end(), chunk.begin(), chunk.end());
      send("{\"type\":\"clipboard.chunk.ack\",\"requestId\":\"pullc-1\",\"index\":0,\"offset\":" + number(got.size()) + "}");
    }
  }
  require(got == content && digest == clipboardDigest(content), "lane: the large file arrived changed");
  require(peer.waitFor([&] { return peer.count("clipboard.item.end", "pullc-2") == 1; }), "lane: the file that waited was not served");
  // The connection ends during a file: nothing more goes out for it, and the next connection is served again.
  pull("pullc-3", first);
  require(peer.waitFor([&] { return peer.count("clipboard.chunk", "pullc-3") >= 80; }), "lane: the third file was not served");
  send("{\"type\":\"clipboard.channel.closed\"}");
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  size_t sent = 0; { std::lock_guard lock(peer.m); sent = peer.count("clipboard.chunk", "pullc-3"); }
  require(!peer.waitFor([&] { return peer.count("clipboard.chunk", "pullc-3") > sent || peer.count("clipboard.error", "pullc-3") > 0; }, std::chrono::milliseconds(300)), "lane: a file went on after its connection had ended");
  worker.message(JsonParser::parse(readyJson("qa-lane", true)), 2);
  const std::string again = prefix + "0000000000000009";
  worker.message(JsonParser::parse("{\"type\":\"clipboard.read\",\"requestId\":\"" + again + "\"}"), 2);
  require(peer.waitFor([&] { return peer.count("clipboard.entries", again) == 1; }), "lane: the next connection was not served");
  worker.message(JsonParser::parse("{\"type\":\"clipboard.complete\",\"requestId\":\"" + again + "\"}"), 2);
  worker.message(JsonParser::parse("{\"type\":\"clipboard.pull\",\"requestId\":\"pullc-1\",\"offerId\":\"" + again + "\",\"index\":0,\"offset\":0}"), 2);
  require(peer.waitFor([&] { return peer.count("clipboard.item.end", "pullc-1") == 2; }), "lane: the next connection's file was not served");
  // Stopping while a file waits for acknowledgements returns at once.
  const auto stopping = std::chrono::steady_clock::now();
  worker.stop();
  require(std::chrono::steady_clock::now() - stopping < std::chrono::seconds(2), "lane: the worker did not stop");
  std::cout << "{\"servingLaneChecks\":true}\n";
}
// The relay takes the data of the oldest request only and ends the channel for any other. So a list asked for while a file is on its way
// follows the file, and a file asked for after the list follows the list; the copy it belongs to stays although others were copied since.
// A file leaves room in the channel's queue: with the count of sent messages behind, it waits, and goes on when the queue has emptied.
void answerOrderChecks(const std::filesystem::path& root) {
  const auto file = root / L"src" / L"order.bin", tiny = root / L"src" / L"small.bin", folder = root / L"src" / L"many";
  std::vector<uint8_t> content(12 * 1024 * 1024); for (size_t i = 0; i < content.size(); ++i) content[i] = uint8_t(i * 11 % 241);
  { std::ofstream out(file, std::ios::binary); out.write(reinterpret_cast<const char*>(content.data()), std::streamsize(content.size())); }
  { std::ofstream out(tiny, std::ios::binary); out << "small"; }
  std::filesystem::create_directories(folder);
  constexpr size_t many = clip::eagerManifestEntries + 60;
  for (size_t i = 0; i < many; ++i) { std::ofstream out(folder / (L"f" + std::to_wstring(i) + L".txt")); out << i; }
  Peer peer; std::atomic<DWORD> sequence{7};
  auto access = standIn(file);
  access.watch.sequence = [&] { return sequence.load(); };
  access.readFormats = [&](HWND, const clip::ReadOptions&) { clip::Snapshot snapshot; snapshot.sequence = sequence; snapshot.files = {sequence == 7 ? file : sequence == 8 ? folder : tiny}; return snapshot; };
  ClipboardWorker worker("qa-order", [&](const std::string& out) { peer.output(out); }, [] { return true; }, root / L"transfers-order", access);
  const auto send = [&](const std::string& json) { worker.message(JsonParser::parse(json), 1); };
  auto ready = readyJson("qa-order", true); ready.insert(ready.size() - 1, ",\"clipboardDeferred\":\"manifest-on-paste-v1\"");
  send(ready);
  const std::string prefix = "0123456789abcdef0123456789abcdef-", large = prefix + "0000000000000001", listed = prefix + "0000000000000002", little = prefix + "0000000000000003";
  const auto offered = [&](const std::string& id) {
    send("{\"type\":\"clipboard.read\",\"requestId\":\"" + id + "\"}");
    require(peer.waitFor([&] { return peer.count("clipboard.offer", id) == 1; }), "order: the copy was not offered");
    send("{\"type\":\"clipboard.complete\",\"requestId\":\"" + id + "\"}");
  };
  const auto ask = [&](const char* type, const char* id, const std::string& offer) { send(std::string("{\"type\":\"") + type + "\",\"requestId\":\"" + id + "\",\"offerId\":\"" + offer + "\"" + (std::string(type) == "clipboard.pull" ? ",\"index\":0,\"offset\":0}" : "}")); };
  const auto of = [&](const std::string& id) { size_t n = 0; for (const auto& p : peer.packets) n += p.get("requestId").string() == id; return n; };
  offered(large);
  ask("clipboard.pull", "pullc-1", large);
  require(peer.waitFor([&] { return peer.count("clipboard.chunk", "pullc-1") >= 80; }), "order: the large file was not served");
  sequence = 8; offered(listed);
  { std::lock_guard lock(peer.m); for (const auto& p : peer.packets) if (p.get("requestId").string() == listed) require(p.get("deferred").boolean(), "order: the folder was not announced without its list"); }
  ask("clipboard.manifest", "pullc-2", listed);
  require(!peer.waitFor([&] { return of("pullc-2") > 0; }, std::chrono::milliseconds(300)), "order: a list was answered before the file ahead of it was out");
  sequence = 9; offered(little);
  ask("clipboard.pull", "pullc-3", little);
  require(!peer.waitFor([&] { return of("pullc-2") || of("pullc-3"); }, std::chrono::milliseconds(400)), "order: a later request was answered before the file ahead of it was out");
  // The file is taken to its end; then the list and the small file follow in that order.
  size_t taken = 0; uint64_t got = 0; std::vector<std::string> sequenceOf;
  for (bool over = false; !over;) {
    std::vector<Json> fresh;
    require(peer.waitFor([&] { for (; taken < peer.packets.size(); ++taken) if (peer.packets[taken].get("requestId").string().rfind("pullc-", 0) == 0) fresh.push_back(peer.packets[taken]); return !fresh.empty(); }), ("order: the answers stopped after " + (sequenceOf.empty() ? std::string("nothing") : sequenceOf.back()) + ", " + number(got) + " bytes, failures " + number(peer.stage(ClipboardDiagnostic::pullFailed))).c_str());
    // (The channel tells how many messages have reached the socket; a list waits for that.)
    { size_t out = 0; { std::lock_guard lock(peer.m); out = peer.packets.size(); } send("{\"type\":\"clipboard.flow\",\"sent\":" + number(out) + "}"); }
    for (const auto& p : fresh) {
      const auto id = p.get("requestId").string(), type = p.get("type").string();
      if (type == "clipboard.error") throw std::runtime_error("order: " + id + " was refused: " + p.get("reason").string());
      if (sequenceOf.empty() || sequenceOf.back() != id) sequenceOf.push_back(id);
      if (type == "clipboard.chunk") {
        const auto bytes = clipboardChunk(p.get("data").string(), clip::formatsChunkBytes).size(); if (id == "pullc-1") got += bytes;
        send("{\"type\":\"clipboard.chunk.ack\",\"requestId\":\"" + id + "\",\"index\":0,\"offset\":" + number(id == "pullc-1" ? got : bytes) + "}");
      }
      if (type == "clipboard.item.end" && id == "pullc-3") over = true;
    }
  }
  require(sequenceOf == std::vector<std::string>({"pullc-1", "pullc-2", "pullc-3"}), "order: the answers came mixed or in another order");
  { std::lock_guard lock(peer.m); size_t entries = 0; for (const auto& p : peer.packets) if (p.get("type").string() == "clipboard.entries" && p.get("requestId").string() == "pullc-2") entries += std::get<Json::Array>(p.get("entries").value).size();
    require(entries == many + 1, "order: the list is not whole"); }
  // The channel tells that almost nothing has been sent: the file waits. Then the queue has emptied: it goes out.
  send("{\"type\":\"clipboard.flow\",\"sent\":1}");
  ask("clipboard.pull", "pullc-4", little);
  require(!peer.waitFor([&] { return of("pullc-4") > 0; }, std::chrono::milliseconds(300)), "order: a file was put into a full queue");
  send("{\"type\":\"clipboard.flow\",\"sent\":100000}");
  require(peer.waitFor([&] { return peer.count("clipboard.item.end", "pullc-4") == 1; }), "order: the file did not go on with the queue empty");
  worker.stop();
  std::cout << "{\"answerOrderChecks\":true}\n";
}
// What a paste may count on while others are under way. Same items: Windows moved the clipboard's number without a new copy (a format added,
// the same files copied again), and the first file is still served. Kept copy: a file that waits behind a large one is served although
// something else was copied meanwhile. Taken up: the worker is just taking a request when the last file ends; it still follows the list
// that was waiting before it. Slow line: a new copy is announced behind a file's data, and is given time while that data arrives.
// Prompt: a UAC prompt covers the desktop in the middle of a paste, which goes on to its end: the file under way, the folder's list that
// waits behind it, the file behind that. The lock screen ends the file it meets, and nothing begins behind it.
void waitingPasteChecks(const std::filesystem::path& root) {
  const auto file = root / L"src" / L"waiting.bin", tiny = root / L"src" / L"waiting.txt", folder = root / L"src" / L"list";
  std::vector<uint8_t> content(12 * 1024 * 1024); for (size_t i = 0; i < content.size(); ++i) content[i] = uint8_t(i * 7 % 243);
  { std::ofstream out(file, std::ios::binary); out.write(reinterpret_cast<const char*>(content.data()), std::streamsize(content.size())); }
  { std::ofstream out(tiny, std::ios::binary); out << "small"; }
  std::filesystem::create_directories(folder);
  constexpr size_t many = clip::eagerManifestEntries + 60;
  for (size_t i = 0; i < many; ++i) { std::ofstream out(folder / (L"f" + std::to_wstring(i) + L".txt")); out << i; }
  const std::string prefix = "0123456789abcdef0123456789abcdef-", first = prefix + "0000000000000001", second = prefix + "0000000000000002", third = prefix + "0000000000000003";
  struct Desk {
    Peer peer; std::atomic<DWORD> sequence{7}, workerThread{0}; std::atomic<HWND> listening{nullptr}; std::atomic<bool> holding{false}, held{false}, covered{false}, locked{false};
    std::mutex shared; std::vector<std::filesystem::path> selection; std::unique_ptr<ClipboardWorker> worker; size_t taken = 0; std::map<std::string, uint64_t> got; std::vector<std::string> order; bool acknowledge = true;
    void select(DWORD number, const std::filesystem::path& path) { { std::lock_guard lock(shared); selection = {path}; } sequence = number; }
    clip::Snapshot snapshot() { clip::Snapshot out; std::lock_guard lock(shared); out.sequence = sequence; out.files = selection; return out; }
    void send(const std::string& json) { worker->message(JsonParser::parse(json), 1); }
    void ask(const char* type, const char* id, const std::string& offer) { send(std::string("{\"type\":\"") + type + "\",\"requestId\":\"" + id + "\",\"offerId\":\"" + offer + "\"" + (std::string(type) == "clipboard.pull" ? ",\"index\":0,\"offset\":0}" : "}")); }
    void offered(const std::string& id) {
      send("{\"type\":\"clipboard.read\",\"requestId\":\"" + id + "\"}");
      require(peer.waitFor([&] { return peer.count("clipboard.offer", id) == 1; }), "waiting: the copy was not offered");
      send("{\"type\":\"clipboard.complete\",\"requestId\":\"" + id + "\"}");
    }
    // Takes what is served, acknowledging it, until the item of `id` has ended. The first answer of each request is kept in `order`.
    void take(const std::string& id, std::chrono::milliseconds pace = {}) {
      for (bool over = false; !over;) {
        std::vector<Json> fresh; size_t out = 0;
        require(peer.waitFor([&] { for (; taken < peer.packets.size(); ++taken) if (peer.packets[taken].get("requestId").string().rfind("pullc-", 0) == 0) fresh.push_back(peer.packets[taken]); out = peer.packets.size(); return !fresh.empty(); }), ("waiting: nothing more came for " + id).c_str());
        send("{\"type\":\"clipboard.flow\",\"sent\":" + number(out) + "}");
        for (const auto& p : fresh) {
          const auto of = p.get("requestId").string(), type = p.get("type").string();
          if (type == "clipboard.error") throw std::runtime_error("waiting: " + of + " was refused: " + p.get("reason").string());
          if (order.empty() || order.back() != of) order.push_back(of);
          if (type == "clipboard.chunk") {
            got[of] += clipboardChunk(p.get("data").string(), clip::formatsChunkBytes).size();
            if (pace.count()) std::this_thread::sleep_for(pace);
            send("{\"type\":\"clipboard.chunk.ack\",\"requestId\":\"" + of + "\",\"index\":0,\"offset\":" + number(got[of]) + "}");
          }
          if (type == "clipboard.item.end" && of == id) over = true;
        }
      }
    }
  };
  const auto start = [&](Desk& desk, const wchar_t* folderName, const std::filesystem::path& selected, std::chrono::milliseconds answerWait = std::chrono::seconds(30)) {
    auto access = standIn(file); desk.select(7, selected); access.answerWait = answerWait;
    // As Windows: the clipboard opens for a window of this program only.
    access.read = [&desk](HWND window, bool, bool) { if (!window || !IsWindow(window)) throw std::runtime_error("clipboard_owner_unavailable"); return desk.snapshot(); };
    access.readFormats = [&desk](HWND window, const clip::ReadOptions&) { if (!window || !IsWindow(window)) throw std::runtime_error("clipboard_owner_unavailable"); desk.workerThread = GetCurrentThreadId(); return desk.snapshot(); };
    access.watch.add = [&desk](HWND window) { desk.listening = window; return true; };
    access.watch.sequence = [&desk] {
      if (desk.holding && GetCurrentThreadId() == desk.workerThread) { desk.held = true; for (int i = 0; desk.holding && i < 1000; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
      return desk.sequence.load(); };
    access.sessionOpen = [&desk] { return !desk.locked.load(); };
    desk.worker = std::make_unique<ClipboardWorker>("qa-waiting", [&desk](const std::string& out) { desk.peer.output(out); }, [&desk] { return !desk.covered && !desk.locked; }, root / folderName, access);
    auto ready = readyJson("qa-waiting", true); ready.insert(ready.size() - 1, ",\"clipboardDeferred\":\"manifest-on-paste-v1\"");
    desk.send(ready);
  };
  {
    Desk desk; start(desk, L"transfers-same", tiny); desk.offered(first);
    desk.sequence = 70;  // the same file, another number
    desk.ask("clipboard.pull", "pullc-1", first); desk.take("pullc-1");
    require(desk.got["pullc-1"] == 5, "waiting: the file of an unchanged copy did not arrive");
    // Another file is a new copy: what was not being pasted is no longer served.
    desk.select(71, file); desk.offered(second); desk.select(72, tiny);
    desk.ask("clipboard.pull", "pullc-2", second);
    require(desk.peer.waitFor([&] { return desk.peer.count("clipboard.error", "pullc-2") == 1; }), "waiting: a copy that is gone was served");
  }
  {
    Desk desk; start(desk, L"transfers-kept", file); desk.offered(first);
    desk.send("{\"type\":\"clipboard.watch\",\"sessionId\":\"qa-waiting\",\"enabled\":true}");
    require(desk.peer.waitFor([&] { return desk.listening.load() != nullptr; }), "waiting: the watch did not start");
    desk.ask("clipboard.pull", "pullc-1", first);
    require(desk.peer.waitFor([&] { return desk.peer.count("clipboard.chunk", "pullc-1") >= 80; }), "waiting: the large file was not served");
    desk.select(8, tiny); desk.offered(second);
    desk.ask("clipboard.pull", "pullc-2", second);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    desk.select(9, folder);
    require(PostMessageW(desk.listening, WM_CLIPBOARDUPDATE, 0, 0) != FALSE, "post change");
    require(desk.peer.waitFor([&] { for (const auto& p : desk.peer.packets) if (p.get("type").string() == "clipboard.changed" && p.get("sequence").number(-1) == 9) return true; return false; }), "waiting: the newer copy was not announced");
    desk.take("pullc-2");
    require(desk.got["pullc-1"] == content.size() && desk.got["pullc-2"] == 5, "waiting: a file that waited its turn did not arrive whole");
  }
  {
    Desk desk; start(desk, L"transfers-taken", file); desk.offered(first);
    desk.ask("clipboard.pull", "pullc-1", first);
    require(desk.peer.waitFor([&] { return desk.peer.count("clipboard.chunk", "pullc-1") >= 80; }), "waiting: the large file was not served");
    desk.select(8, folder); desk.offered(second); desk.ask("clipboard.manifest", "pullc-2", second);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));  // (the paste begins while its copy is the one selected)
    desk.select(9, tiny); desk.offered(third);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));  // (the worker is at rest: what it is held at is the next request)
    desk.holding = true; desk.ask("clipboard.pull", "pullc-3", third);
    require([&] { for (int i = 0; i < 600 && !desk.held; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5)); return desk.held.load(); }(), "waiting: the worker did not take the request up");
    desk.take("pullc-1"); std::this_thread::sleep_for(std::chrono::milliseconds(150));
    desk.holding = false; desk.take("pullc-3");
    require(desk.order == std::vector<std::string>({"pullc-1", "pullc-2", "pullc-3"}), "waiting: a later request was answered before the list that waited");
  }
  {
    Desk desk; start(desk, L"transfers-slow", file, std::chrono::milliseconds(600)); desk.offered(first);
    desk.ask("clipboard.pull", "pullc-1", first);
    require(desk.peer.waitFor([&] { return desk.peer.count("clipboard.chunk", "pullc-1") >= 80; }), "waiting: the large file was not served");
    desk.select(8, tiny);
    desk.send("{\"type\":\"clipboard.read\",\"requestId\":\"" + second + "\"}");
    require(desk.peer.waitFor([&] { return desk.peer.count("clipboard.offer", second) == 1; }), "waiting: the copy was not announced");
    desk.take("pullc-1", std::chrono::milliseconds(8));  // 274 pieces: more than 2 s
    { std::lock_guard lock(desk.peer.m); require(desk.peer.count("clipboard.error", second) == 0, "waiting: a copy timed out although the line was only slow"); }
    desk.send("{\"type\":\"clipboard.complete\",\"requestId\":\"" + second + "\"}");
    // With nothing arriving any more, a copy that is not answered does end.
    desk.select(9, file);
    desk.send("{\"type\":\"clipboard.read\",\"requestId\":\"" + third + "\"}");
    require(desk.peer.waitFor([&] { return desk.peer.count("clipboard.error", third) == 1; }), "waiting: a copy nobody answers did not end");
  }
  {
    Desk desk; start(desk, L"transfers-prompt", file); desk.offered(first);
    desk.ask("clipboard.pull", "pullc-1", first);
    require(desk.peer.waitFor([&] { return desk.peer.count("clipboard.chunk", "pullc-1") >= 80; }), "waiting: the large file was not served");
    desk.select(8, folder); desk.offered(second); desk.covered = true;
    desk.ask("clipboard.manifest", "pullc-2", second); desk.ask("clipboard.pull", "pullc-3", first); desk.take("pullc-3");
    { std::lock_guard lock(desk.peer.m); size_t entries = 0; for (const auto& p : desk.peer.packets) if (p.get("type").string() == "clipboard.entries" && p.get("requestId").string() == "pullc-2") entries += std::get<Json::Array>(p.get("entries").value).size();
      require(desk.got["pullc-1"] == content.size() && entries == many + 1 && desk.got["pullc-3"] == content.size(), "waiting: a paste under a UAC prompt did not arrive whole"); }
    const auto refused = [&](const std::string& id) { return desk.peer.waitFor([&] { for (const auto& p : desk.peer.packets) if (p.get("type").string() == "clipboard.error" && p.get("requestId").string() == id) return p.get("reason").string() == "no_interactive_session"; return false; }); };
    // Larger than the window: it waits for acknowledgements that do not come.
    desk.ask("clipboard.pull", "pullc-4", first);
    require(desk.peer.waitFor([&] { return desk.peer.count("clipboard.chunk", "pullc-4") >= 1; }), "waiting: the file was not served again");
    desk.locked = true; require(refused("pullc-4"), "waiting: the lock screen did not end a paste");
    desk.ask("clipboard.pull", "pullc-5", first); desk.ask("clipboard.manifest", "pullc-6", second);
    require(refused("pullc-5") && refused("pullc-6"), "waiting: a paste began behind the lock screen");
  }
  std::cout << "{\"waitingPasteChecks\":5}\n";
}
// A paste that meets the lock screen while the PC pulls a file: the pull ends with the reason the PC shows for a
// secure desktop (no_interactive_session), not as a failed transfer, and the record carries the same reason.
void pullAwayChecks(const std::filesystem::path& root) {
  const auto file = root / L"src" / L"away.bin";
  { std::vector<char> bytes(6 * 1024 * 1024); for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = char(i * 11 % 241); std::ofstream out(file, std::ios::binary); out.write(bytes.data(), std::streamsize(bytes.size())); }
  for (const bool queue : {true, false}) {
    Peer peer;
    std::atomic<bool> allowed{true}; auto access = standIn(file); access.sessionOpen = [] { return false; };
    ClipboardWorker worker("qa-pull-away", [&](const std::string& text) { peer.output(text); }, [&] { return allowed.load(); }, root / (queue ? L"transfers-away-queue" : L"transfers-away"), access);
    const auto send = [&](const std::string& json) { worker.message(JsonParser::parse(json)); };
    send(readyJson("qa-pull-away", queue));
    const std::string read = "0123456789abcdef0123456789abcdef-0000000000000001";
    send("{\"type\":\"clipboard.read\",\"requestId\":\"" + read + "\"}");
    require(peer.waitFor([&] { return peer.count("clipboard.entries", read) == 1; }), "pull away: the copy was not offered");
    send("{\"type\":\"clipboard.complete\",\"requestId\":\"" + read + "\"}");
    send("{\"type\":\"clipboard.pull\",\"requestId\":\"pullc-1\",\"offerId\":\"" + read + "\",\"index\":0,\"offset\":0}");
    // The file is larger than the window, so the pull waits for acknowledgements that do not come; then the lock screen.
    require(peer.waitFor([&] { return peer.count("clipboard.chunk", "pullc-1") >= 1; }), "pull away: the pull did not start");
    allowed = false;
    require(peer.waitFor([&] { return peer.count("clipboard.error", "pullc-1") == 1; }), "pull away: the pull did not end behind the lock screen");
    {
      std::lock_guard lock(peer.m);
      std::string reason;
      for (const auto& p : peer.packets) if (p.get("type").string() == "clipboard.error" && p.get("requestId").string() == "pullc-1") reason = p.get("reason").string();
      require(reason == "no_interactive_session", ("pull away: the PC was told " + reason + " for the lock screen").c_str());
      require(peer.count("clipboard.item.end", "pullc-1") == 0, "pull away: the pull ended as complete");
      size_t failed = 0;
      for (const auto& d : peer.diagnostics)
        if (d.get("stage").number(-1) == double(ClipboardDiagnostic::pullFailed)) {
          ++failed;
          require(d.get("error").number(-1) == double(clipboardReasonCode("no_interactive_session")), "pull away: the record names another reason");
          require(d.get("cause").number(-1) == double(clipboardCauseCode("clipboard_desktop_unavailable")), "pull away: the record names another cause");
        }
      require(failed == 1, "pull away: the pull's failure was not recorded once");
    }
    worker.stop();
  }
  std::cout << "{\"pullAwayChecks\":2}\n";
}
}

int wmain(int argc, wchar_t** argv) {
  try {
    require(argc == 2, "Pass a new own QA directory");
    encodingChecks();
    const auto root = std::filesystem::absolute(argv[1]);
    require(!std::filesystem::exists(root) && root.filename().wstring().rfind(L"run-", 0) == 0, "Unsafe QA directory");
    std::filesystem::create_directories(root / L"src");
    // What Windows says of this very session: a desktop that is ready is in front and unlocked.
    require(!clipboardDesktopReady() || clipboardSessionOpen(), "the session of a ready desktop reads as locked or switched away");
    watchStartChecks(root);
    desktopAwayRaceChecks(root);
    desktopAwayChecks(root);
    fastPathChecks();
    readAheadChecks(root);
    const auto file = root / L"src" / L"copied.bin";
    { std::vector<char> bytes(3 * 1024 * 1024); for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = char(i * 131 % 251); std::ofstream out(file, std::ios::binary); out.write(bytes.data(), std::streamsize(bytes.size())); }

    ClipboardWorkerAccess access;
    const auto refuse = [](const char* what) { return std::runtime_error(std::string("the test must not touch the clipboard: ") + what); };
    access.read = [&](HWND, bool, bool) -> clip::Snapshot { throw refuse("read"); };
    access.putText = [&](HWND, const std::wstring&, std::optional<DWORD>) -> DWORD { throw refuse("putText"); };
    access.putFiles = [&](HWND, const std::vector<std::filesystem::path>&, std::optional<DWORD>) -> DWORD { throw refuse("putFiles"); };
    access.publishOffer = [&](const std::shared_ptr<clip::PullOffer>&, std::optional<DWORD>) -> DWORD { throw refuse("publishOffer"); };
    access.offerCurrent = [](const std::shared_ptr<clip::PullOffer>&) { return false; };
    access.withdrawOffer = [](const std::shared_ptr<clip::PullOffer>&) -> DWORD { return 0; };
    std::atomic<uint32_t> formats{1}; std::atomic<DWORD> sequence{7}; std::atomic<HWND> listening{nullptr};
    access.formats = [&] { return formats.load(); };
    access.watch.add = [&](HWND window) { listening = window; return true; }; access.watch.remove = [](HWND) {};
    access.watch.sequence = [&] { return sequence.load(); }; access.watch.owner = []() -> HWND { return nullptr; };
    // The VM's copy: this test's own file, as a clipboard read would have found it.
    access.readFormats = [&](HWND, const clip::ReadOptions&) { clip::Snapshot snapshot; snapshot.sequence = 7; snapshot.files = {file}; return snapshot; };

    Peer peer;
    ClipboardWorker worker("qa-pull-cancel", [&](const std::string& text) { peer.output(text); }, [] { return true; }, root / L"transfers", access);
    const auto send = [&](const std::string& json) { worker.message(JsonParser::parse(json)); };
    // An on-paste pair with the sequence-numbered request ids of clipboard sync (the field pair).
    send("{\"type\":\"clipboard.ready\",\"sessionId\":\"qa-pull-cancel\",\"protocol\":\"clipboard-v1\",\"clipboardSync\":true,"
         "\"clipboardPolicy\":{\"textToRemote\":true,\"filesToRemote\":true,\"textToLocal\":true,\"filesToLocal\":true},\"limits\":{"
         "\"scaleProfile\":1,\"limitsProfile\":2,\"formatsProfile\":2,\"pullProfile\":1,\"maxOffers\":" + number(clip::maxLiveOffers) +
         ",\"chunkBytes\":" + number(clip::formatsChunkBytes) + ",\"windowUnits\":" + number(clip::SendWindow::defaultUnits) + ",\"windowBytes\":" + number(clip::SendWindow::defaultBytes) +
         ",\"maxFiles\":" + number(clip::maxEntries) + ",\"maxFileBytes\":" + number(clip::scaleBytes) + ",\"maxTotalBytes\":" + number(clip::scaleBytes) +
         ",\"maxTextBytes\":" + number(clip::maxTextBytes) + ",\"maxTextUnits\":" + number(clip::maxTextUnits) + ",\"maxEntries\":" + number(clip::maxEntries) +
         ",\"maxDepth\":" + number(clip::maxDepth) + ",\"maxPathChars\":" + number(clip::maxPathChars) + ",\"maxRichBytes\":" + number(clip::maxRichBytes) +
         ",\"onPasteProfile\":1,\"pushTextBytes\":" + number(clip::pushTextBytes) + ",\"pushImageBytes\":" + number(clip::pushImageBytes) + "}}");
    // The PC reads the VM's copy: it is offered (manifest only) and kept for pulls.
    const std::string read = "0123456789abcdef0123456789abcdef-0000000000000001";
    send("{\"type\":\"clipboard.read\",\"requestId\":\"" + read + "\"}");
    require(peer.waitFor([&] { return peer.count("clipboard.entries", read) == 1; }), "the copy was not offered");
    send("{\"type\":\"clipboard.complete\",\"requestId\":\"" + read + "\"}");
    // A paste on the PC pulls the file; the window fills (no acknowledgements) and the Host waits.
    send("{\"type\":\"clipboard.pull\",\"requestId\":\"pullc-1\",\"offerId\":\"" + read + "\",\"index\":0,\"offset\":0}");
    require(peer.waitFor([&] { return peer.count("clipboard.chunk", "pullc-1") >= 20; }), "the pull was not served");
    // The user cancels on the PC.
    send("{\"type\":\"clipboard.cancel\",\"requestId\":\"pullc-1\"}");
    require(peer.waitFor([&] { return peer.stage(ClipboardDiagnostic::peerCancelled) == 1; }), "the peer's cancel was not recorded");
    // The same cancel, queued behind the pull it stopped, is not a second failure of that pull.
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    {
      std::lock_guard lock(peer.m);
      require(peer.stage(ClipboardDiagnostic::pullFailed) == 0, "an ended pull's queued cancel was recorded as a failed pull");
      require(peer.count("clipboard.error", "pullc-1") == 0, "an ended pull's queued cancel was answered with clipboard.error");
    }
    // The offer is still served: the next paste pulls it again.
    send("{\"type\":\"clipboard.pull\",\"requestId\":\"pullc-2\",\"offerId\":\"" + read + "\",\"index\":0,\"offset\":0}");
    require(peer.waitFor([&] { return peer.count("clipboard.chunk", "pullc-2") >= 1; }), "the offer was not served again");
    {
      // The chunk built by the emit fast path is the file's bytes, canonical base64 in an ordinary chunk message.
      std::lock_guard lock(peer.m); std::ifstream in(file, std::ios::binary); std::vector<uint8_t> first(clip::formatsChunkBytes); in.read(reinterpret_cast<char*>(first.data()), std::streamsize(first.size()));
      for (const auto& p : peer.packets) if (p.get("type").string() == "clipboard.chunk" && p.get("requestId").string() == "pullc-2" && p.get("offset").number(-1) == 0) {
        require(p.get("index").number(-1) == 0 && clipboardChunk(p.get("data").string(), clip::formatsChunkBytes) == first, "a served chunk does not carry the file's bytes"); }
    }
    {
      // A copy of files is announced after 80 ms of quiet, text after the 250 ms the settled hint promises. The change notification
      // is posted to the worker's own message window; the "clipboard" is the stand-in sequence and formats above.
      send("{\"type\":\"clipboard.cancel\",\"requestId\":\"pullc-2\"}");  // the second paste ends
      require(peer.waitFor([&] { return peer.stage(ClipboardDiagnostic::peerCancelled) == 2; }), "the second pull did not end");
      send("{\"type\":\"clipboard.watch\",\"sessionId\":\"qa-pull-cancel\",\"enabled\":true}");
      require(peer.waitFor([&] { return listening.load() != nullptr; }), "the watch did not start");
      const HWND window = listening.load();
      const auto announced = [&](DWORD value, uint32_t kinds) {
        sequence = value; formats = kinds; const auto start = std::chrono::steady_clock::now();
        require(PostMessageW(window, WM_CLIPBOARDUPDATE, 0, 0) != FALSE, "post change");
        require(peer.waitFor([&] { for (const auto& p : peer.packets) if (p.get("type").string() == "clipboard.changed" && p.get("sequence").number(-1) == double(value)) return true; return false; }), "the change was not announced");
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
      };
      const auto files = announced(8, 1), text = announced(9, 8);
      std::cout << "{\"announceMs\":{\"files\":" << files << ",\"text\":" << text << "}}\n";
      require(files < 200, "a file copy waited the text quiet before it was announced");
      require(text >= 240, "a text copy was announced before its settled quiet");
    }
    worker.stop();
    pullQueueChecks(root);
    servingLaneChecks(root);
    answerOrderChecks(root);
    waitingPasteChecks(root);
    pullAwayChecks(root);
    unreadableCopyChecks(root);
    personTokenChecks(root);
    std::filesystem::remove_all(root);
    std::cout << "{\"passed\":true,\"clipboardTouched\":false}\n";
    return 0;
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
