// wlan-watch-v1: windows/runner/wlan_streaming.h, location_use.h and
// wlan_link_speed.cpp.
//  - The WLAN service is a model in this file (Fake): one adapter whose
//    settings, channel, signal and answers the cases set. It counts every call
//    the class must not make ("strays"): a call on a closed handle, a query
//    Windows ties to location consent (the current connection), a
//    notification source other than auto configuration, a second client beside
//    one still open.
//  - The class works on a thread of its own: Wlan below waits for what a case
//    needs, and for that thread's end before the next case.
//  - The location store is a tree this test writes under HKEY_CURRENT_USER and
//    removes; the store Windows keeps is only read (counted, never listed).
//  - The link speed reader runs against a real adapter of this PC.
//  - Last, the class as the app builds it against this PC's own WLAN service:
//    printed, and required only to agree with itself. A PC without Wi-Fi shows
//    nothing more than "no service" or "no adapter" there.
#include <winsock2.h>
#include <ws2ipdef.h>
#include <iphlpapi.h>
#include <windows.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

#include "wlan_streaming.h"

namespace {
int failures = 0, checks = 0;
void Check(bool ok, const char* what) {
  ++checks;
  if (!ok) { ++failures; std::printf("FAIL %s\n", what); }
}
template <typename Done> bool Until(Done&& done, int ms = 3000) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  while (!done()) {
    if (std::chrono::steady_clock::now() > end) return false;
    Sleep(2);
  }
  return true;
}
uint64_t Now() {
  FILETIME now; GetSystemTimeAsFileTime(&now);
  return static_cast<uint64_t>(now.dwHighDateTime) << 32 | now.dwLowDateTime;
}
constexpr uint64_t kSecond = 10'000'000;

const GUID kAdapter = {0x11111111, 0x2222, 0x3333, {1, 2, 3, 4, 5, 6, 7, 8}};
const HANDLE kHandle = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(0x5150));

struct Fake {
  std::mutex lock;
  std::shared_mutex calling;  // Windows lets a notification in flight end before it closes a client
  DWORD openResult = ERROR_SUCCESS;
  bool open = false;
  int opened = 0, closed = 0, strays = 0, leftSet = 0;
  bool present = true, connected = true;
  ULONG channel = 149; LONG rssi = -52; uint64_t receive = 866'700'000ull, transmit = 720'000'000ull;
  DWORD channelResult = ERROR_SUCCESS, rssiResult = ERROR_SUCCESS, speedResult = NO_ERROR, settingResult = ERROR_SUCCESS, setResult = ERROR_SUCCESS;
  BOOL streaming = FALSE, scanning = TRUE;
  int sets = 0, queries = 0;
  DWORD slowMs = 0, slowSetMs = 0, slowOpenMs = 0;
  bool deaf = false;  // the driver takes a setting and does not hold it
  WLAN_NOTIFICATION_CALLBACK callback = nullptr; PVOID context = nullptr;
  void Reset() {
    std::lock_guard<std::mutex> hold(lock);
    openResult = ERROR_SUCCESS; open = false; opened = closed = strays = leftSet = 0; present = connected = true;
    channel = 149; rssi = -52; receive = 866'700'000ull; transmit = 720'000'000ull;
    channelResult = rssiResult = settingResult = setResult = ERROR_SUCCESS; speedResult = NO_ERROR;
    streaming = FALSE; scanning = TRUE; sets = queries = 0; slowMs = slowSetMs = slowOpenMs = 0; deaf = false; callback = nullptr; context = nullptr;
  }
} fake;
template <typename Change> void With(Change&& change) { std::lock_guard<std::mutex> hold(fake.lock); change(); }
template <typename Value> auto Seen(Value&& value) { std::lock_guard<std::mutex> hold(fake.lock); return value(); }

// Under fake.lock.
bool Live(HANDLE handle) {
  if (fake.open && handle == kHandle) return true;
  ++fake.strays; return false;
}
DWORD WINAPI FakeOpen(DWORD, PVOID, PDWORD version, PHANDLE handle) {
  if (const DWORD slow = Seen([] { return fake.slowOpenMs; })) Sleep(slow);
  std::lock_guard<std::mutex> hold(fake.lock);
  if (fake.openResult != ERROR_SUCCESS) return fake.openResult;
  if (fake.open) ++fake.strays;
  fake.open = true; ++fake.opened; *version = 2; *handle = kHandle;
  return ERROR_SUCCESS;
}
DWORD WINAPI FakeClose(HANDLE handle, PVOID) {
  std::unique_lock<std::shared_mutex> wait(fake.calling);
  std::lock_guard<std::mutex> hold(fake.lock);
  if (!Live(handle)) return ERROR_INVALID_HANDLE;
  if (fake.connected && (fake.streaming || !fake.scanning)) ++fake.leftSet;  // the class did not set them back itself
  fake.open = false; ++fake.closed; fake.callback = nullptr; fake.context = nullptr;
  fake.streaming = FALSE; fake.scanning = TRUE;  // per client: Windows drops what this one asked for
  return ERROR_SUCCESS;
}
DWORD WINAPI FakeEnum(HANDLE handle, PVOID, PWLAN_INTERFACE_INFO_LIST* list) {
  std::lock_guard<std::mutex> hold(fake.lock);
  if (!Live(handle)) return ERROR_INVALID_HANDLE;
  auto* made = static_cast<PWLAN_INTERFACE_INFO_LIST>(std::calloc(1, sizeof(WLAN_INTERFACE_INFO_LIST)));
  if (!made) return ERROR_NOT_ENOUGH_MEMORY;
  made->dwNumberOfItems = fake.present ? 1 : 0;
  made->InterfaceInfo[0].InterfaceGuid = kAdapter;
  made->InterfaceInfo[0].isState = fake.connected ? wlan_interface_state_connected : wlan_interface_state_disconnected;
  *list = made;
  return ERROR_SUCCESS;
}
DWORD WINAPI FakeSet(HANDLE handle, const GUID* adapter, WLAN_INTF_OPCODE opcode, DWORD size, const PVOID data, PVOID) {
  if (const DWORD slow = Seen([] { return fake.slowSetMs; })) Sleep(slow);
  std::lock_guard<std::mutex> hold(fake.lock);
  if (!Live(handle)) return ERROR_INVALID_HANDLE;
  if (!adapter || !IsEqualGUID(*adapter, kAdapter) || size != sizeof(BOOL) || !data) { ++fake.strays; return ERROR_INVALID_PARAMETER; }
  ++fake.sets;
  if (fake.setResult != ERROR_SUCCESS) return fake.setResult;
  const BOOL value = *static_cast<const BOOL*>(data);
  if (opcode == wlan_intf_opcode_media_streaming_mode) { if (!fake.deaf) fake.streaming = value; }
  else if (opcode == wlan_intf_opcode_background_scan_enabled) { if (!fake.deaf) fake.scanning = value; }
  else { ++fake.strays; return ERROR_NOT_SUPPORTED; }
  return ERROR_SUCCESS;
}
DWORD WINAPI FakeQuery(HANDLE handle, const GUID* adapter, WLAN_INTF_OPCODE opcode, PVOID, PDWORD size, PVOID* data, PWLAN_OPCODE_VALUE_TYPE type) {
  DWORD slow = 0;
  { std::lock_guard<std::mutex> hold(fake.lock); if (!Live(handle)) return ERROR_INVALID_HANDLE; slow = fake.slowMs; }
  if (slow) Sleep(slow);  // a driver that answers late (it is scanning)
  std::lock_guard<std::mutex> hold(fake.lock);
  if (!Live(handle)) return ERROR_INVALID_HANDLE;  // closed under a call: a stray
  if (!adapter || !IsEqualGUID(*adapter, kAdapter)) { ++fake.strays; return ERROR_INVALID_PARAMETER; }
  ++fake.queries;
  uint32_t value = 0; DWORD result = ERROR_SUCCESS;
  switch (opcode) {
    case wlan_intf_opcode_channel_number: result = fake.channelResult; value = fake.channel; break;
    case wlan_intf_opcode_rssi: result = fake.rssiResult; value = static_cast<uint32_t>(fake.rssi); break;
    case wlan_intf_opcode_media_streaming_mode: result = fake.settingResult; value = static_cast<uint32_t>(fake.streaming); break;
    case wlan_intf_opcode_background_scan_enabled: result = fake.settingResult; value = static_cast<uint32_t>(fake.scanning); break;
    default: ++fake.strays; return ERROR_ACCESS_DENIED;  // e.g. the current connection: location consent on Windows 11 24H2
  }
  if (result != ERROR_SUCCESS) return result;
  void* made = std::malloc(sizeof(value));
  if (!made) return ERROR_NOT_ENOUGH_MEMORY;
  std::memcpy(made, &value, sizeof(value));
  *data = made; *size = sizeof(value); *type = wlan_opcode_value_type_query_only;
  return ERROR_SUCCESS;
}
DWORD WINAPI FakeNotify(HANDLE handle, DWORD source, BOOL, WLAN_NOTIFICATION_CALLBACK callback, PVOID context, PVOID, PDWORD) {
  std::lock_guard<std::mutex> hold(fake.lock);
  if (!Live(handle)) return ERROR_INVALID_HANDLE;
  if (source != WLAN_NOTIFICATION_SOURCE_ACM) ++fake.strays;
  fake.callback = callback; fake.context = context;
  return ERROR_SUCCESS;
}
VOID WINAPI FakeFree(PVOID memory) { std::free(memory); }
DWORD FakeSpeed(const GUID* adapter, uint64_t* receive, uint64_t* transmit) noexcept {
  std::lock_guard<std::mutex> hold(fake.lock);
  if (!adapter || !IsEqualGUID(*adapter, kAdapter)) { ++fake.strays; return ERROR_INVALID_PARAMETER; }
  if (fake.speedResult != NO_ERROR) return fake.speedResult;
  *receive = fake.receive; *transmit = fake.transmit;
  return NO_ERROR;
}
multitap::WlanFunctions Functions() {
  multitap::WlanFunctions made;
  made.open = &FakeOpen; made.close = &FakeClose; made.enumerate = &FakeEnum; made.set = &FakeSet;
  made.query = &FakeQuery; made.notify = &FakeNotify; made.free = &FakeFree; made.speed = &FakeSpeed;
  return made;
}
// A notification as Windows gives it, on the caller's thread.
void Fire(DWORD code, DWORD source = WLAN_NOTIFICATION_SOURCE_ACM) {
  std::shared_lock<std::shared_mutex> flight(fake.calling);
  WLAN_NOTIFICATION_CALLBACK callback = nullptr; PVOID context = nullptr;
  { std::lock_guard<std::mutex> hold(fake.lock); callback = fake.callback; context = fake.context; }
  if (!callback) return;
  WLAN_NOTIFICATION_DATA data{};
  data.NotificationSource = source; data.NotificationCode = code; data.InterfaceGuid = kAdapter;
  callback(&data, context);
}

// The location store the class is given.
std::mutex usesLock;
multitap::LocationUses uses;
bool usesThrow = false;
multitap::LocationUses ReadUses() {
  std::lock_guard<std::mutex> hold(usesLock);
  if (usesThrow) throw std::bad_alloc();
  return uses;
}
void SetUses(bool readable, std::vector<multitap::LocationUseSpan> spans, bool fails = false) {
  std::lock_guard<std::mutex> hold(usesLock);
  uses.readable = readable; uses.spans = std::move(spans); usesThrow = fails;
}
struct Wlan : multitap::WlanStreaming {
  using WlanStreaming::WlanStreaming;
  ~Wlan() { Ended(); }
  // Hold, and the service has answered.
  bool Held() { Hold(); return Until([&] { return tried(); }); }
  // Release, and the stream's thread is through.
  bool Ended() { Release(); return Finished(10000); }
  // Touch, and what it asked for is set.
  bool Touched() { Touch(); return Until([] { return Seen([] { return fake.streaming == TRUE && fake.scanning == FALSE; }); }); }
};
double Ms(std::chrono::steady_clock::time_point began) { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count(); }
bool Recorded(Wlan& wlan, Wlan::ScanRecord& record) { return Until([&] { return wlan.TakeScanRecord(record); }); }

void ServiceCases() {
  {  // No WLAN service: nothing held, nothing read, the code kept.
    fake.Reset(); SetUses(true, {});
    With([] { fake.openResult = ERROR_SERVICE_NOT_ACTIVE; });
    Wlan wlan(Functions(), &ReadUses, 20);
    wlan.Held();
    Check(!wlan.held() && wlan.tried() && wlan.TakeAnswerMs() >= 0 && wlan.TakeAnswerMs() == -1 && wlan.error() == ERROR_SERVICE_NOT_ACTIVE && wlan.mode() == Wlan::kNoWifi, "no service: not held, the code kept");
    Sleep(60);
    const Wlan::Link link = wlan.link(); Wlan::ScanRecord record;
    Check(link.channel == -1 && link.negDbm == -1 && link.mbps == -1 && !wlan.TakeScanRecord(record), "no service: nothing read");
    wlan.Ended();
    Check(Seen([] { return fake.opened == 0 && fake.closed == 0 && fake.queries == 0 && fake.strays == 0; }), "no service: no call after the refusal");
  }
  {  // No adapter, then one that is not connected.
    fake.Reset(); With([] { fake.present = false; });
    Wlan wlan(Functions(), &ReadUses, 20);
    wlan.Held(); Sleep(60);
    Check(wlan.held() && wlan.mode() == Wlan::kNoWifi && wlan.link().channel == -1, "no adapter: held, nothing set, nothing read");
    Check(Seen([] { return fake.sets == 0 && fake.queries == 0; }), "no adapter: no setting and no query");
    wlan.Ended();
    Check(Seen([] { return fake.closed == 1 && fake.strays == 0; }), "no adapter: closed once");
  }
  {  // A connected adapter: set, sampled, set back.
    fake.Reset();
    Wlan wlan(Functions(), &ReadUses, 20);
    wlan.Held();
    Check(wlan.held() && wlan.mode() == Wlan::kSet && wlan.error() == 0, "connected: both settings taken");
    Check(Seen([] { return fake.streaming == TRUE && fake.scanning == FALSE; }), "connected: streaming mode on, background scans off");
    Check(Until([&] { return wlan.link().channel == 149; }), "connected: the channel is read");
    const Wlan::Link link = wlan.link();
    Check(link.negDbm == 52 && link.mbps == 867, "connected: the signal and the receive link speed");
    Check(wlan.TakeLinks() == 0 && wlan.TakeHops() == 0 && wlan.TakeScans() == 0, "connected: no event yet");
    wlan.Held();
    Check(Seen([] { return fake.opened == 1; }), "held again: one client");
    wlan.Ended();
    Check(!wlan.held() && wlan.mode() == Wlan::kNoWifi && wlan.link().channel == -1, "released: nothing held, the sample gone");
    Check(Seen([] { return fake.closed == 1 && fake.leftSet == 0 && fake.strays == 0; }), "released: set back before the close, closed once");
    wlan.Ended();
    Check(Seen([] { return fake.closed == 1; }), "released again: nothing");
    wlan.Held();
    Check(wlan.held() && Seen([] { return fake.opened == 2; }) && Until([&] { return wlan.link().channel == 149; }), "held after a release: a new client, sampled again");
  }
}

void ScanCases() {
  {  // A scan that follows a use of location by seconds.
    fake.Reset();
    Wlan wlan(Functions(), &ReadUses, 20);
    wlan.Held();
    Check(Until([&] { return wlan.link().channel == 149; }), "scan: sampled first");
    const uint64_t now = Now();
    SetUses(true, {{now - 9000 * kSecond, now - 8990 * kSecond}, {now - 32 * kSecond / 10, 0}});
    Fire(wlan_notification_acm_scan_complete);
    Check(wlan.TakeScans() == 1, "scan: counted at once");
    Wlan::ScanRecord record;
    Check(Recorded(wlan, record), "scan: a record follows");
    Check(record.set == 0, "scan: both settings were in force");
    Check(record.location == multitap::LocationAtScan::kBegan && record.locationMs >= 3200 && record.locationMs <= 3700, "scan: a use of location began 3.2 s before");
    Check(!wlan.TakeScanRecord(record), "scan: the record is taken once");
    Fire(wlan_notification_acm_scan_fail);
    Check(wlan.TakeScans() == 1 && Recorded(wlan, record), "a failed scan left the channel too: counted and recorded");
    Fire(wlan_notification_acm_scan_complete, WLAN_NOTIFICATION_SOURCE_MSM);
    Fire(wlan_notification_acm_scan_list_refresh);
    Sleep(60);
    Check(wlan.TakeScans() == 0 && !wlan.TakeScanRecord(record), "other notifications are not scans");
  }
  {  // What the location service was doing: nothing, in use, unreadable, no memory.
    fake.Reset();
    Wlan wlan(Functions(), &ReadUses, 20);
    wlan.Held();
    Wlan::ScanRecord record;
    SetUses(true, {});
    Fire(wlan_notification_acm_scan_complete);
    Check(Recorded(wlan, record) && record.location == multitap::LocationAtScan::kNone && record.set == 0, "location: no use recorded");
    const uint64_t now = Now();
    SetUses(true, {{now - 600 * kSecond, 0}});
    Fire(wlan_notification_acm_scan_complete);
    Check(Recorded(wlan, record) && record.location == multitap::LocationAtScan::kInUse && record.locationMs == 0, "location: in use since ten minutes");
    SetUses(false, {});
    Fire(wlan_notification_acm_scan_complete);
    Check(Recorded(wlan, record) && record.location == -1 && record.set == 0, "location: a store that cannot be read is not a 'none'");
    SetUses(true, {}, true);
    Fire(wlan_notification_acm_scan_complete);
    Check(Recorded(wlan, record) && record.location == -1 && record.set == 0, "location: a reader that fails leaves the rest of the record");
    SetUses(true, {});
  }
  {  // Whether the settings were still in force.
    fake.Reset();
    Wlan wlan(Functions(), &ReadUses, 20);
    wlan.Held();
    Wlan::ScanRecord record;
    With([] { fake.streaming = FALSE; });
    Fire(wlan_notification_acm_scan_complete);
    Check(Recorded(wlan, record) && record.set == 1, "settings: streaming mode was lost");
    With([] { fake.streaming = TRUE; fake.scanning = TRUE; });
    Fire(wlan_notification_acm_scan_complete);
    Check(Recorded(wlan, record) && record.set == 2, "settings: background scans were back on");
    With([] { fake.streaming = FALSE; });
    Fire(wlan_notification_acm_scan_complete);
    Check(Recorded(wlan, record) && record.set == 3, "settings: both lost");
    wlan.Touched();
    Check(Seen([] { return fake.streaming == TRUE && fake.scanning == FALSE; }), "settings: what a scan found lost is set again at the next Touch");
    Fire(wlan_notification_acm_scan_complete);
    Check(Recorded(wlan, record) && record.set == 0, "settings: in force again at the scan after");
    const int sets = Seen([] { return fake.sets; });
    wlan.Touch(); Sleep(60);
    Check(Seen([] { return fake.sets; }) == sets, "settings: a scan that found them in force sets nothing");
    With([] { fake.settingResult = ERROR_ACCESS_DENIED; });
    Fire(wlan_notification_acm_scan_complete);
    Check(Recorded(wlan, record) && record.set == -1 && record.location == multitap::LocationAtScan::kNone, "settings: a refused query is 'not told', the location is still read");
  }
  {  // Settings lost between scans, on a connection that did not change: found at the next sample, set again, counted once.
    fake.Reset();
    Wlan wlan(Functions(), &ReadUses, 20);
    wlan.Held();
    Check(Until([&] { return wlan.link().channel == 149; }) && wlan.TakeRearms() == 0, "rearm: nothing lost at first");
    With([] { fake.streaming = FALSE; });
    Check(Until([&] { return wlan.TakeRearms() == 1; }), "rearm: a lost setting is found without a scan");
    Sleep(100);
    Check(wlan.TakeRearms() == 0 && Seen([] { return fake.streaming == FALSE; }), "rearm: counted once while it waits for the Touch");
    Check(wlan.Touched(), "rearm: set again at the Touch");
    Sleep(100);
    Check(wlan.TakeRearms() == 0, "rearm: in force again, nothing more counted");
    With([] { fake.scanning = TRUE; });
    Check(Until([&] { return wlan.TakeRearms() == 1; }), "rearm: background scans found on again");
    Check(wlan.Touched(), "rearm: and turned off again");
  }
  {  // The Touch comes while a slow driver is being asked: the sample under way still reads the lost setting, and counts nothing new.
    fake.Reset();
    Wlan wlan(Functions(), &ReadUses, 20);
    wlan.Held();
    Check(Until([&] { return wlan.link().channel == 149; }) && wlan.TakeRearms() == 0, "touch in a sample: nothing lost at first");
    With([] { fake.streaming = FALSE; fake.slowMs = 40; });
    Check(Until([&] { return wlan.TakeRearms() == 1; }), "touch in a sample: found");
    const int asked = Seen([] { return fake.queries; });
    Check(Until([&] { return Seen([] { return fake.queries; }) > asked; }) && wlan.Touched(), "touch in a sample: set again");
    Sleep(400);
    Check(wlan.TakeRearms() == 0, "touch in a sample: counted once");
  }
  {  // What Windows refused at the start was never taken: not a loss, and not asked for again every sample.
    fake.Reset(); With([] { fake.setResult = ERROR_ACCESS_DENIED; });
    Wlan wlan(Functions(), &ReadUses, 20);
    wlan.Held();
    Check(wlan.mode() == Wlan::kRefused && wlan.error() == ERROR_ACCESS_DENIED, "refused: the mode and the code say so");
    Check(Until([&] { return wlan.link().channel == 149; }), "refused: the link is still read");
    Sleep(100);
    wlan.Touch(); Sleep(60);
    Check(wlan.TakeRearms() == 0 && Seen([] { return fake.sets == 2; }), "refused: no rearm counted, nothing asked again");
  }
  {  // A driver that takes the calls and does not hold the settings: set again three times in a row, then left alone.
    fake.Reset(); With([] { fake.deaf = true; });
    Wlan wlan(Functions(), &ReadUses, 20);
    wlan.Held();
    Check(wlan.mode() == Wlan::kSet, "not held: the calls were taken");
    uint64_t rearms = 0;
    Check(Until([&] { wlan.Touch(); rearms += wlan.TakeRearms(); return rearms >= 3; }), "not held: set again three times in a row");
    for (int n = 0; n < 12; ++n) { Sleep(25); wlan.Touch(); rearms += wlan.TakeRearms(); }
    Check(rearms == 3, "not held: and not a fourth time");
    Check(Seen([] { return fake.sets; }) == 8, "not held: two calls at the start, two for each of the three, none after");
    Wlan::ScanRecord record;
    Fire(wlan_notification_acm_scan_complete);
    Check(Recorded(wlan, record) && record.set == 3, "not held: a scan still records that they were off");
    // The settings hold again (here: after a new connection): the count starts over.
    With([] { fake.deaf = false; });
    Fire(wlan_notification_acm_connection_complete);
    Check(wlan.Touched(), "held again: set at the connection's Touch");
    Sleep(100);
    Check(wlan.TakeRearms() == 0, "held again: nothing counted");
    With([] { fake.streaming = FALSE; });
    Check(Until([&] { return wlan.TakeRearms() == 1; }), "held again: a later loss is set again");
  }
  {  // A new connection drops both settings: that is the connection's Touch, not a rearm.
    fake.Reset();
    Wlan wlan(Functions(), &ReadUses, 60000);
    wlan.Held();
    Check(Until([&] { return wlan.link().channel == 149; }, 1000), "reconnect: sampled first");
    const int before = Seen([] { return fake.queries; });
    With([] { fake.streaming = FALSE; fake.scanning = TRUE; });
    Fire(wlan_notification_acm_connection_complete);
    Check(Until([&] { return Seen([] { return fake.queries; }) >= before + 4; }, 1000), "reconnect: sampled at once");
    Check(wlan.TakeLinks() == 1 && wlan.TakeRearms() == 0, "reconnect: a new connection, not a rearm");
    Check(wlan.Touched() && wlan.mode() == Wlan::kSet, "reconnect: set at the Touch");
  }
  {  // A scan of an adapter that is not connected: counted as before, no record.
    fake.Reset(); With([] { fake.connected = false; });
    Wlan wlan(Functions(), &ReadUses, 20);
    wlan.Held();
    Check(wlan.mode() == Wlan::kNoWifi, "not connected: nothing set");
    Fire(wlan_notification_acm_scan_complete);
    Sleep(80);
    Wlan::ScanRecord record;
    Check(wlan.TakeScans() == 1 && !wlan.TakeScanRecord(record) && wlan.link().channel == -1, "not connected: the scan is counted, nothing recorded or sampled");
    // It connects: counted, set at the next Touch, sampled.
    With([] { fake.connected = true; });
    Fire(wlan_notification_acm_connection_complete);
    Check(wlan.TakeLinks() == 1, "a new connection is counted");
    Check(Until([&] { return wlan.link().channel == 149; }), "a new connection is sampled at once");
    Check(Seen([] { return fake.streaming == FALSE; }), "a new connection is not set before the Touch");
    Check(wlan.Touched() && Until([&] { return wlan.mode() == Wlan::kSet; }), "a new connection is set at the Touch");
    wlan.Touch(); Sleep(60);
    Check(Seen([] { return fake.sets == 2; }), "a second Touch sets nothing again");
  }
}

void LinkCases() {
  {  // What a driver does not say stays unknown.
    fake.Reset(); With([] { fake.rssiResult = ERROR_NOT_SUPPORTED; });
    Wlan wlan(Functions(), &ReadUses, 20);
    wlan.Held();
    Check(Until([&] { return wlan.link().channel == 149; }) && wlan.link().negDbm == -1 && wlan.link().mbps == 867, "no signal from the driver: the rest is read");
    With([] { fake.rssiResult = ERROR_SUCCESS; fake.rssi = 0; });
    Sleep(80);
    Check(wlan.link().negDbm == -1, "a signal of 0 dBm is no reading");
    With([] { fake.rssi = -71; fake.speedResult = ERROR_NOT_FOUND; });
    Check(Until([&] { return wlan.link().negDbm == 71 && wlan.link().mbps == -1; }), "no link speed: unknown, the signal read");
    With([] { fake.speedResult = NO_ERROR; fake.receive = 0; });
    Sleep(80);
    Check(wlan.link().mbps == -1, "a link speed of zero is no reading");
    With([] { fake.receive = 72'200'000ull; });
    Check(Until([&] { return wlan.link().mbps == 72; }), "72.2 Mbps");
    With([] { fake.channelResult = ERROR_GEN_FAILURE; });
    Check(Until([&] { return wlan.link().channel == -1; }) && wlan.TakeHops() == 0, "no channel: unknown, not a change");
    With([] { fake.channelResult = ERROR_SUCCESS; });
    Check(Until([&] { return wlan.link().channel == 149; }) && wlan.TakeHops() == 0, "the same channel after a gap is no change");
  }
  {  // Another channel: another access point or band.
    fake.Reset();
    Wlan wlan(Functions(), &ReadUses, 20);
    wlan.Held();
    Check(Until([&] { return wlan.link().channel == 149; }), "hops: sampled first");
    With([] { fake.channel = 36; });
    Check(Until([&] { return wlan.link().channel == 36; }), "hops: the new channel");
    Check(wlan.TakeHops() == 1, "hops: one change");
    Sleep(100);
    Check(wlan.TakeHops() == 0, "hops: staying is no change");
    With([] { fake.channel = 6; });
    Check(Until([&] { return wlan.link().channel == 6; }), "hops: 2.4 GHz");
    With([] { fake.channel = 36; });
    Check(Until([&] { return wlan.link().channel == 36; }) && wlan.TakeHops() == 2, "hops: there and back is two");
    With([] { fake.channel = 5000; });
    Check(Until([&] { return wlan.link().channel == -1; }) && wlan.TakeHops() == 0, "a channel no band has is no reading");
  }
  {  // Release does not wait longer than the call in flight, and nothing is called after the close.
    fake.Reset(); With([] { fake.slowMs = 60; });
    Wlan wlan(Functions(), &ReadUses, 20);
    wlan.Held();
    Sleep(15);
    const auto began = std::chrono::steady_clock::now();
    wlan.Release();
    const double took = Ms(began);
    std::printf("release under a slow driver: %.2f ms\n", took);
    Check(took < 40, "release under a slow driver returns at once");
    Check(wlan.Finished(5000), "release under a slow driver: its thread ends by itself");
    Check(Seen([] { return fake.closed == 1 && fake.strays == 0 && fake.leftSet == 0; }), "release under a slow driver: no call after the close");
  }
  {  // A driver that takes a second for every setting, and a service that takes one to open: the window's thread never waits.
    fake.Reset(); With([] { fake.slowSetMs = 1000; fake.slowOpenMs = 500; });
    Wlan wlan(Functions(), &ReadUses, 20);
    auto began = std::chrono::steady_clock::now();
    wlan.Hold();
    const double held = Ms(began);
    Check(held < 40 && !wlan.held() && !wlan.tried() && wlan.TakeAnswerMs() == -1, "slow settings: Hold returns at once, nothing claimed yet");
    wlan.Touch(); wlan.TakeScans(); wlan.link();
    Check(Ms(began) < 60, "slow settings: nor do Touch and the readers wait");
    Check(Until([&] { return wlan.tried(); }, 5000) && wlan.held() && wlan.mode() == Wlan::kSet, "slow settings: taken in the end");
    const int64_t answer = wlan.TakeAnswerMs();
    Check(answer >= 2300 && answer < 5000, "slow settings: the time the service took is known");
    // The stream ends and the next one starts while the settings are still being put back.
    began = std::chrono::steady_clock::now();
    wlan.Release(); wlan.Hold();
    const double again = Ms(began);
    Check(again < 40 && Seen([] { return fake.opened == 1 && fake.closed == 0; }), "slow settings: the next stream does not wait for the last one's end either");
    With([] { fake.slowSetMs = 0; fake.slowOpenMs = 0; });
    Check(Until([&] { return wlan.tried(); }, 8000) && wlan.mode() == Wlan::kSet && Seen([] { return fake.opened == 2 && fake.closed == 1 && fake.strays == 0 && fake.streaming == TRUE && fake.scanning == FALSE; }), "slow settings: one client after the other, and the new one's settings stand");
    std::printf("slow settings: hold %.2f ms, the service answered after %lld ms, release and hold %.2f ms\n", held, static_cast<long long>(answer), again);
    // A window closed while the service has not answered: its thread ends by itself.
    With([] { fake.slowSetMs = 300; });
    { multitap::WlanStreaming closing(Functions(), &ReadUses, 20); }
    Check(wlan.Ended() && Seen([] { return fake.closed == 2 && fake.leftSet == 0 && fake.strays == 0; }), "slow settings: ended, set back, closed");
  }
  {  // The app's own pace (seconds between samples): a scan, a new connection and a release do not wait for it.
    fake.Reset(); SetUses(true, {});
    Wlan wlan(Functions(), &ReadUses, 60000);
    wlan.Held();
    Check(Until([&] { return wlan.link().channel == 149; }, 1000), "long period: the first sample comes at once");
    Fire(wlan_notification_acm_scan_complete);
    Wlan::ScanRecord record;
    Check(Until([&] { return wlan.TakeScanRecord(record); }, 1000) && record.set == 0, "long period: a scan is looked at at once");
    With([] { fake.channel = 44; });
    Fire(wlan_notification_acm_connection_complete);
    Check(Until([&] { return wlan.link().channel == 44; }, 1000) && wlan.TakeHops() == 1, "long period: a new connection is sampled at once");
    const auto began = std::chrono::steady_clock::now();
    wlan.Ended();
    Check(Ms(began) < 1000, "long period: a release does not wait for the next sample");
    Check(Seen([] { return fake.closed == 1 && fake.strays == 0 && fake.leftSet == 0; }), "long period: closed once, set back");
  }
  {  // Streams starting and ending while Windows notifies.
    fake.Reset(); SetUses(true, {{Now() - kSecond, 0}});
    std::atomic<bool> done{false};
    std::thread windows([&] {
      const DWORD codes[] = {wlan_notification_acm_scan_complete, wlan_notification_acm_connection_complete, wlan_notification_acm_scan_fail, wlan_notification_acm_disconnected};
      for (unsigned n = 0; !done.load(); ++n) { Fire(codes[n % 4], n % 7 == 6 ? WLAN_NOTIFICATION_SOURCE_MSM : WLAN_NOTIFICATION_SOURCE_ACM); if (n % 16 == 0) Sleep(0); }
    });
    Wlan wlan(Functions(), &ReadUses, 1);
    uint64_t scans = 0, records = 0;
    for (int cycle = 0; cycle < 300; ++cycle) {
      if (cycle % 2) wlan.Held(); else wlan.Hold();
      if (cycle % 3 == 0) Sleep(1);
      wlan.Touch();
      scans += wlan.TakeScans(); wlan.TakeLinks(); wlan.TakeHops();
      Wlan::ScanRecord record; if (wlan.TakeScanRecord(record)) ++records;
      if (cycle % 5) wlan.Release(); else wlan.Ended();
    }
    Check(wlan.Finished(20000), "churn: the last stream's thread ends");
    done = true; windows.join();
    std::printf("churn: 300 streams, %llu scans counted, %llu records\n", static_cast<unsigned long long>(scans), static_cast<unsigned long long>(records));
    std::printf("churn: %d clients opened (a stream that ended before its thread came to it opens none)\n", Seen([] { return fake.opened; }));
    Check(Seen([] { return fake.opened >= 150 && fake.opened <= 300 && fake.closed == fake.opened; }), "churn: every client closed");
    Check(Seen([] { return fake.strays == 0; }), "churn: no stray call");
    Check(Seen([] { return fake.leftSet == 0; }), "churn: settings set back every time");
    Check(scans > 0, "churn: scans were counted");
  }
}

// A store as Windows lays it out, under this test's own key.
void StoreCases() {
  const std::wstring base = L"Software\\MultitapNativeTest-" + std::to_wstring(GetCurrentProcessId());
  const std::wstring store = base + L"\\location";
  const auto qword = [&](const std::wstring& key, const wchar_t* name, uint64_t value) {
    return RegSetKeyValueW(HKEY_CURRENT_USER, (store + key).c_str(), name, REG_QWORD, &value, sizeof(value)) == ERROR_SUCCESS;
  };
  const auto text = [&](const std::wstring& key, const wchar_t* name, const wchar_t* value) {
    return RegSetKeyValueW(HKEY_CURRENT_USER, (store + key).c_str(), name, REG_SZ, value, static_cast<DWORD>((wcslen(value) + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
  };
  multitap::LocationUses none;
  multitap::ReadLocationUses(HKEY_CURRENT_USER, store.c_str(), none);
  Check(!none.readable && none.spans.empty(), "store: a missing key is not readable");

  bool made = text(L"", L"Value", L"Allow");
  made = made && qword(L"\\Vendor.App_abc", L"LastUsedTimeStart", 1000) && qword(L"\\Vendor.App_abc", L"LastUsedTimeStop", 2000);
  made = made && text(L"\\Vendor.App_abc", L"Value", L"Allow");
  made = made && text(L"\\Never.Used_xyz", L"Value", L"Allow");                        // consent only: no use
  made = made && text(L"\\Wrong.Type_q", L"LastUsedTimeStart", L"12345");             // not a time
  made = made && qword(L"\\Zero.Start_z", L"LastUsedTimeStart", 0);                    // never used
  made = made && text(L"\\NonPackaged", L"Value", L"Allow");
  made = made && qword(L"\\NonPackaged\\C:#Program Files#Tool#tool.exe", L"LastUsedTimeStart", 5000);  // no stop: still going
  made = made && qword(L"\\NonPackaged\\D:#x.exe", L"LastUsedTimeStart", 3000) && qword(L"\\NonPackaged\\D:#x.exe", L"LastUsedTimeStop", 3500);
  Check(made, "store: the test tree was written");
  multitap::LocationUses read;
  multitap::ReadLocationUses(HKEY_CURRENT_USER, store.c_str(), read);
  Check(read.readable && read.spans.size() == 3, "store: three uses, the rest passed over");
  bool app = false, tool = false, other = false;
  for (const auto& span : read.spans) {
    app = app || (span.start == 1000 && span.stop == 2000);
    tool = tool || (span.start == 5000 && span.stop == 0);
    other = other || (span.start == 3000 && span.stop == 3500);
  }
  Check(app && tool && other, "store: a packaged app and both programs, with their times");
  multitap::ReadLocationUses(HKEY_CURRENT_USER, (base + L"\\absent").c_str(), read);
  multitap::ReadLocationUses(HKEY_CURRENT_USER, store.c_str(), read);
  Check(read.readable && read.spans.size() == 6, "store: a second store adds to the first, a missing one changes nothing");

  // More keys than are walked.
  bool many = true;
  for (int n = 0; n < 1100 && many; ++n) many = qword(L"\\NonPackaged\\many" + std::to_wstring(n), L"LastUsedTimeStart", 7000 + n);
  multitap::LocationUses cut;
  multitap::ReadLocationUses(HKEY_CURRENT_USER, store.c_str(), cut);
  Check(many && cut.readable && cut.spans.size() == 1 + 1024, "store: a level is cut at 1024 keys");
  Check(RegDeleteTreeW(HKEY_CURRENT_USER, base.c_str()) == ERROR_SUCCESS, "store: the test tree is removed");

  // The store Windows keeps on this PC: read, counted, never listed.
  const multitap::LocationUses live = multitap::ReadLocationUses();
  std::printf("this PC's location store: readable %d, uses recorded %zu\n", live.readable ? 1 : 0, live.spans.size());
}

void AtScanCases() {
  using multitap::LocationAtScan; using multitap::LocationAtScanTime; using multitap::LocationUseSpan;
  const uint64_t scan = 1'000'000 * kSecond;
  const auto at = [&](std::vector<LocationUseSpan> spans) { return LocationAtScanTime(spans, scan); };
  Check(at({}).kind == LocationAtScan::kNone, "at scan: nothing recorded");
  Check(at({{scan - 3 * kSecond, 0}}).kind == LocationAtScan::kBegan && at({{scan - 3 * kSecond, 0}}).ms == 3000, "at scan: began 3 s before");
  Check(at({{scan - 3 * kSecond, scan - 2 * kSecond}}).kind == LocationAtScan::kBegan, "at scan: began and ended before it");
  Check(at({{scan, 0}}).kind == LocationAtScan::kBegan && at({{scan, 0}}).ms == 0, "at scan: began at the same instant");
  Check(at({{scan + 1, 0}}).kind == LocationAtScan::kNone, "at scan: a use that began after it did not ask for it");
  Check(at({{scan - 60 * kSecond, scan - 59 * kSecond}}).kind == LocationAtScan::kBegan && at({{scan - 60 * kSecond, 0}}).ms == 60000, "at scan: a minute before still counts");
  Check(at({{scan - 60 * kSecond - 1, scan - 59 * kSecond}}).kind == LocationAtScan::kNone, "at scan: over a minute before and ended is none");
  Check(at({{scan - 600 * kSecond, 0}}).kind == LocationAtScan::kInUse, "at scan: going on since ten minutes (no stop)");
  Check(at({{scan - 600 * kSecond, scan - 900 * kSecond}}).kind == LocationAtScan::kInUse, "at scan: going on (the stop is of the use before)");
  Check(at({{scan - 600 * kSecond, scan + kSecond}}).kind == LocationAtScan::kInUse, "at scan: ended after the scan");
  Check(at({{scan - 600 * kSecond, scan - kSecond}}).kind == LocationAtScan::kNone, "at scan: ended a second before");
  const auto two = at({{scan - 40 * kSecond, 0}, {scan - 5 * kSecond, scan - 4 * kSecond}, {scan - 900 * kSecond, 0}});
  Check(two.kind == LocationAtScan::kBegan && two.ms == 5000, "at scan: the newest beginning wins, over one going on");
  Check(at({{0, 0}}).kind == LocationAtScan::kNone, "at scan: no start is no use");
}

// The link speed reader against Windows' own table.
void LinkSpeedCase() {
  PMIB_IF_TABLE2 table = nullptr;
  if (GetIfTable2(&table) != NO_ERROR || !table) { Check(false, "link speed: this PC's adapter table"); return; }
  bool compared = false;
  const GUID zero{};
  for (ULONG n = 0; n < table->NumEntries && !compared; ++n) {
    const MIB_IF_ROW2& row = table->Table[n];
    if (row.OperStatus != IfOperStatusUp || row.Type == IF_TYPE_SOFTWARE_LOOPBACK || IsEqualGUID(row.InterfaceGuid, zero) || !row.ReceiveLinkSpeed || !row.InterfaceAndOperStatusFlags.HardwareInterface) continue;
    uint64_t receive = 0, transmit = 0;
    const DWORD read = multitap::WlanAdapterLinkSpeed(&row.InterfaceGuid, &receive, &transmit);
    std::printf("link speed of a real adapter: code %lu, receive %llu bps, transmit %llu bps\n", read, static_cast<unsigned long long>(receive), static_cast<unsigned long long>(transmit));
    Check(read == NO_ERROR && receive == row.ReceiveLinkSpeed && transmit == row.TransmitLinkSpeed, "link speed: the same as Windows' table for a real adapter");
    compared = true;
  }
  FreeMibTable(table);
  Check(compared, "link speed: a real adapter was found to compare");
  uint64_t receive = 7, transmit = 9;
  const GUID unknown = {0xdeadbeef, 0x1, 0x2, {9, 9, 9, 9, 9, 9, 9, 9}};
  Check(multitap::WlanAdapterLinkSpeed(&unknown, &receive, &transmit) != NO_ERROR && receive == 7 && transmit == 9, "link speed: an unknown adapter is a code, nothing written");
}

// The class as the app builds it, against this PC's WLAN service.
void RealService() {
  Wlan wlan;
  const auto began = std::chrono::steady_clock::now();
  wlan.Hold();
  const double returned = Ms(began);
  Check(Until([&] { return wlan.tried(); }, 10000), "real service: answered");
  std::printf("this PC's WLAN service: Hold returned after %.2f ms, the service answered after %lld ms\n", returned, static_cast<long long>(wlan.TakeAnswerMs()));
  Sleep(400);
  const Wlan::Link link = wlan.link();
  std::printf("this PC's WLAN service: held %d, mode %d, code %lu, channel %d, signal below zero %d dBm, link %d Mbps\n", wlan.held() ? 1 : 0, wlan.mode(),
              static_cast<unsigned long>(wlan.error()), link.channel, link.negDbm, link.mbps);
  Check(wlan.tried(), "real service: tried");
  Check(wlan.held() || wlan.mode() == Wlan::kNoWifi, "real service: nothing set without a client");
  Check(wlan.mode() != Wlan::kNoWifi || (link.channel == -1 && link.negDbm == -1 && link.mbps == -1), "real service: no sample without a connected adapter");
  wlan.Ended();
  Check(!wlan.held(), "real service: released");
}
}  // namespace

int main() {
  ServiceCases();
  ScanCases();
  LinkCases();
  StoreCases();
  AtScanCases();
  LinkSpeedCase();
  RealService();
  std::printf("wlan_streaming_test: %d checks, %d failed\n", checks, failures);
  return failures ? 1 : 0;
}
