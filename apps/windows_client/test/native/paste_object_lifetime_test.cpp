// The paste object and its file streams while a paste waits for the other side. The wait lets COM calls of the same
// apartment in (Explorer's cancel, another program taking the clipboard), so a call may lose its last reference or have
// its position moved before it returns. The hooks below do it from inside the wait. No clipboard, no shell, no session.
// What is checked is a reference count or an answer, not "it did not crash": freed memory often still reads.
#include "pull.hpp"
#include <bcrypt.h>
#include <objbase.h>
#include <shlobj.h>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace clip = multitap::clipboard;
namespace {
int checks = 0, failures = 0;
void check(bool ok, const char* what) {
  ++checks;
  if (!ok) { ++failures; std::cout << "FAILED: " << what << "\n"; }
}
struct Asked { uint64_t id; size_t index; uint64_t offset; };
// The offering side: remembers what was asked for; `onWait` runs on the waiting thread, inside the wait.
struct Peer {
  std::vector<Asked> asked; std::vector<uint64_t> cancelled;
  std::function<void()> onWait;
  clip::PullHooks hooks() {
    clip::PullHooks h;
    h.request = [this](uint64_t id, const std::string&, size_t index, uint64_t offset) { asked.push_back({id, index, offset}); };
    h.cancel = [this](uint64_t id) { cancelled.push_back(id); };
    h.waiting = [this, thread = std::this_thread::get_id()](bool on) {
      if (!on || std::this_thread::get_id() != thread || !onWait) return;
      auto once = std::move(onWait); onWait = nullptr; once();
    };
    return h;
  }
};
clip::Item item(const char* kind, const wchar_t* name, uint64_t size) { clip::Item i; i.kind = kind; i.name = name; i.size = size; return i; }
FORMATETC contents(LONG index) { return {CLIPFORMAT(RegisterClipboardFormatW(CFSTR_FILECONTENTS)), nullptr, DVASPECT_CONTENT, index, TYMED_ISTREAM}; }
IStream* streamOf(IDataObject* object) {
  FORMATETC format = contents(0); STGMEDIUM medium{};
  if (object->GetData(&format, &medium) != S_OK || medium.tymed != TYMED_ISTREAM) throw std::runtime_error("No stream");
  return medium.pstm;
}
std::string sha(const std::vector<uint8_t>& bytes) {
  uint8_t digest[32]{}; BCRYPT_ALG_HANDLE algorithm = nullptr; std::string hex;
  if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) throw std::runtime_error("No SHA-256");
  const bool ok = BCryptHash(algorithm, nullptr, 0, const_cast<PUCHAR>(bytes.data()), ULONG(bytes.size()), digest, sizeof(digest)) >= 0;
  BCryptCloseAlgorithmProvider(algorithm, 0); if (!ok) throw std::runtime_error("No SHA-256");
  for (const uint8_t b : digest) { hex += "0123456789abcdef"[b >> 4]; hex += "0123456789abcdef"[b & 15]; }
  return hex;
}

// A Seek that arrives while a Read of the same stream waits: that Read ends, and the stream goes on from the new place.
void seekDuringRead() {
  Peer peer; const std::vector<uint8_t> file(100, 7);
  clip::PullTimeouts timeouts; timeouts.idle = std::chrono::milliseconds(2000);
  auto offer = clip::PullOffer::create("offer-1", {item("file", L"a.bin", file.size())}, {0}, peer.hooks(), timeouts);
  IDataObject* object = offer->dataObject(); IStream* stream = streamOf(object);
  HRESULT moved = E_FAIL;
  peer.onWait = [&] { LARGE_INTEGER to{}; to.QuadPart = 60; moved = stream->Seek(to, STREAM_SEEK_SET, nullptr); };
  uint8_t out[100]{}; ULONG got = 99;
  const HRESULT first = stream->Read(out, sizeof(out), &got);
  check(moved == S_OK, "the seek inside the wait was taken");
  check(first == HRESULT_FROM_WIN32(ERROR_CANCELLED) && got == 0, "the read that was moved away from ends as cancelled");
  check(peer.asked.size() == 1 && peer.cancelled.size() == 1 && peer.cancelled[0] == peer.asked[0].id, "its range was given up");
  // The next read asks for the rest of the file from where the stream is now, and gets it.
  const std::vector<uint8_t> rest(file.begin() + 60, file.end());
  peer.onWait = [&] { offer->deliver(peer.asked.back().id, 60, rest); offer->finish(peer.asked.back().id, sha(rest)); };
  const HRESULT second = stream->Read(out, 40, &got);
  check(second == S_OK && got == 40 && out[0] == 7 && out[39] == 7, "the stream goes on at the new place");
  check(peer.asked.size() == 2 && peer.asked[1].offset == 60, "with a range of its own");
  check(stream->Release() == 0, "nothing else holds the stream"); object->Release();
}
// Two reads at once on one stream (the second from inside the first's wait): the older one ends, neither touches freed memory.
void readDuringRead() {
  Peer peer; const std::vector<uint8_t> file(50, 3);
  clip::PullTimeouts timeouts; timeouts.idle = std::chrono::milliseconds(2000);
  auto offer = clip::PullOffer::create("offer-2", {item("file", L"a.bin", file.size())}, {0}, peer.hooks(), timeouts);
  IDataObject* object = offer->dataObject(); IStream* stream = streamOf(object);
  HRESULT inner = E_FAIL; ULONG innerGot = 0; uint8_t innerOut[50]{};
  peer.onWait = [&] {
    LARGE_INTEGER to{}; to.QuadPart = 10; stream->Seek(to, STREAM_SEEK_SET, nullptr); to.QuadPart = 0; stream->Seek(to, STREAM_SEEK_SET, nullptr);
    const auto deliver = [&] { const auto id = peer.asked.back().id; offer->deliver(id, 0, file); offer->finish(id, sha(file)); };
    // The inner read starts its own range inside the request; its bytes are there before it waits.
    std::thread later([&] { while (peer.asked.size() < 2) Sleep(1); deliver(); });
    inner = stream->Read(innerOut, sizeof(innerOut), &innerGot); later.join();
  };
  uint8_t out[50]{}; ULONG got = 99;
  const HRESULT outer = stream->Read(out, sizeof(out), &got);
  check(inner == S_OK && innerGot == 50 && innerOut[49] == 3, "the newer read got the file");
  check(outer == HRESULT_FROM_WIN32(ERROR_CANCELLED) && got == 0, "the older read ended as cancelled");
  stream->Release(); object->Release();
}
// Explorer lets go of the stream while its read waits: the read ends, and the stream goes only after it.
void releaseDuringRead() {
  Peer peer;
  clip::PullTimeouts timeouts; timeouts.idle = std::chrono::milliseconds(2000);
  auto offer = clip::PullOffer::create("offer-3", {item("file", L"a.bin", 100)}, {0}, peer.hooks(), timeouts);
  IDataObject* object = offer->dataObject(); IStream* stream = streamOf(object);
  ULONG left = 0; peer.onWait = [&] { left = stream->Release(); };
  uint8_t out[100]{}; ULONG got = 99;
  check(stream->Read(out, sizeof(out), &got) == HRESULT_FROM_WIN32(ERROR_CANCELLED) && got == 0, "a read whose reader left ends as cancelled");
  check(left >= 1, "the stream stayed until its read returned");
  object->Release();
}
// The receiving end of IStream::CopyTo: counts what it is given; `onWrite` runs inside its Write.
struct Target final : IStream {
  uint64_t bytes = 0; int writes = 0; std::function<void()> onWrite;
  STDMETHODIMP QueryInterface(REFIID, void** out) override { *out = nullptr; return E_NOINTERFACE; }
  STDMETHODIMP_(ULONG) AddRef() override { return 2; }
  STDMETHODIMP_(ULONG) Release() override { return 1; }
  STDMETHODIMP Read(void*, ULONG, ULONG*) override { return E_NOTIMPL; }
  STDMETHODIMP Write(const void*, ULONG count, ULONG* done) override {
    ++writes; bytes += count; if (done) *done = count;
    if (onWrite) { auto once = std::move(onWrite); onWrite = nullptr; once(); }
    return S_OK;
  }
  STDMETHODIMP Seek(LARGE_INTEGER, DWORD, ULARGE_INTEGER*) override { return E_NOTIMPL; }
  STDMETHODIMP SetSize(ULARGE_INTEGER) override { return E_NOTIMPL; }
  STDMETHODIMP CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override { return E_NOTIMPL; }
  STDMETHODIMP Commit(DWORD) override { return E_NOTIMPL; }
  STDMETHODIMP Revert() override { return E_NOTIMPL; }
  STDMETHODIMP LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
  STDMETHODIMP UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
  STDMETHODIMP Stat(STATSTG*, DWORD) override { return E_NOTIMPL; }
  STDMETHODIMP Clone(IStream**) override { return E_NOTIMPL; }
};
// The same for CopyTo, which goes on reading after a call that let the reader go: once inside its read, once inside the
// target's write, and once whole.
void releaseDuringCopy() {
  clip::PullTimeouts timeouts; timeouts.idle = std::chrono::milliseconds(2000);
  const std::vector<uint8_t> file(100 * 1024, 5); ULARGE_INTEGER all; all.QuadPart = UINT64_MAX;
  for (const std::string when : {"read", "write", "never"}) {
    Peer peer; Target target; ULONG left = 0; ULARGE_INTEGER read{}, written{};
    auto offer = clip::PullOffer::create("offer-6", {item("file", L"a.bin", file.size())}, {0}, peer.hooks(), timeouts);
    IDataObject* object = offer->dataObject(); IStream* stream = streamOf(object);
    const std::vector<uint8_t> block(file.begin(), file.begin() + 64 * 1024), rest(file.begin() + 64 * 1024, file.end());  // 64 KiB is the longest piece
    const auto deliver = [&] { const auto id = peer.asked.back().id; offer->deliver(id, 0, block); offer->deliver(id, block.size(), rest); offer->finish(id, sha(file)); };
    if (when == "read") peer.onWait = [&] { left = stream->Release(); };
    if (when == "never") peer.onWait = deliver;
    if (when == "write") {  // the first block is there, the rest is still on its way
      peer.onWait = [&] { offer->deliver(peer.asked.back().id, 0, block); };
      target.onWrite = [&] { left = stream->Release(); };
    }
    const HRESULT result = stream->CopyTo(&target, all, &read, &written);
    if (when == "never") {
      check(result == S_OK && read.QuadPart == file.size() && written.QuadPart == file.size() && target.bytes == file.size(), "a copy gets the whole file");
      check(stream->Release() == 0, "and keeps nothing");
    } else {
      check(left >= 1, when == "read" ? "the stream stayed until its copy returned (let go inside the read)" : "the stream stayed until its copy returned (let go inside the write)");
      check(result == HRESULT_FROM_WIN32(ERROR_CANCELLED) && target.writes == (when == "read" ? 0 : 1), "a copy whose reader left ends as cancelled");
      check(peer.asked.size() == 1, "and asks for nothing more");
    }
    object->Release();
  }
}
// The last reference to the data object goes while it renders text: the object stays until GetData returns.
void releaseDuringRender() {
  Peer peer; auto hooks = peer.hooks(); ULONG left = 0; IDataObject* object = nullptr; std::shared_ptr<clip::PullOffer> offer;
  clip::PullRenderPolicy policy; policy.synchronous = true; policy.allowed = [] { return true; };
  offer = clip::PullOffer::createContent("offer-4", "text", {item("text", L"", 4)}, std::move(hooks), {}, policy);
  object = offer->dataObject();
  peer.onWait = [&] { offer.reset(); left = object->Release(); };
  FORMATETC format{CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}; STGMEDIUM medium{};
  const HRESULT result = object->GetData(&format, &medium);
  check(FAILED(result) && !medium.hGlobal, "a render whose offer is gone fails");
  check(left >= 1, "the data object stayed until its render returned");
}
// The same from the notice that Explorer's own copy ended: the application may drop the offer in it.
void releaseDuringNotice() {
  Peer peer; auto hooks = peer.hooks(); ULONG left = 0; IDataObject* object = nullptr; std::shared_ptr<clip::PullOffer> offer; bool second = false;
  hooks.operation = [&](bool started) { if (!started) { offer.reset(); left = object->Release(); } };
  hooks.operationState = [&](bool started, HRESULT) { if (!started) second = true; };
  offer = clip::PullOffer::create("offer-5", {item("file", L"a.bin", 1)}, {0}, std::move(hooks));
  object = offer->dataObject(); IDataObjectAsyncCapability* async = nullptr;
  check(object->QueryInterface(__uuidof(IDataObjectAsyncCapability), reinterpret_cast<void**>(&async)) == S_OK && async, "Explorer's own copy is offered");
  async->StartOperation(nullptr); async->Release();
  async->EndOperation(S_OK, nullptr, DROPEFFECT_COPY);
  check(left >= 1 && second, "the data object stayed until both notices were given");
}
}  // namespace

// An argument 1 to 6 runs that case alone.
int main(int argc, char** argv) {
  if (FAILED(OleInitialize(nullptr))) return 3;
  const int only = argc > 1 ? std::atoi(argv[1]) : 0; int number = 0;
  try { for (const auto run : {seekDuringRead, readDuringRead, releaseDuringRead, releaseDuringRender, releaseDuringNotice, releaseDuringCopy}) if (++number == only || !only) run(); }
  catch (const std::exception& error) { std::cout << "FAILED: " << error.what() << "\n"; ++failures; }
  OleUninitialize();
  std::cout << "paste_object_lifetime: " << checks << " checks, " << failures << " failed" << std::endl;
  return failures ? 1 : 0;
}
