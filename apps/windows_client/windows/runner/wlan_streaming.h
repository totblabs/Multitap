#ifndef MULTITAP_WLAN_STREAMING_H_
#define MULTITAP_WLAN_STREAMING_H_
#include <windows.h>
#include <wlanapi.h>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <thread>
#include <utility>
#include "location_use.h"
namespace multitap {
// The link speed Windows reports for a network adapter, in bits per second
// (wlan_link_speed.cpp). A Win32 code when Windows has none.
DWORD WlanAdapterLinkSpeed(const GUID* adapter, uint64_t* receiveBps, uint64_t* transmitBps) noexcept;

// What WlanStreaming calls: wlanapi.dll's own functions, or a test's.
struct WlanFunctions {
  using Open = DWORD(WINAPI*)(DWORD, PVOID, PDWORD, PHANDLE);
  using Close = DWORD(WINAPI*)(HANDLE, PVOID);
  using Enum = DWORD(WINAPI*)(HANDLE, PVOID, PWLAN_INTERFACE_INFO_LIST*);
  using Set = DWORD(WINAPI*)(HANDLE, const GUID*, WLAN_INTF_OPCODE, DWORD, const PVOID, PVOID);
  using Query = DWORD(WINAPI*)(HANDLE, const GUID*, WLAN_INTF_OPCODE, PVOID, PDWORD, PVOID*, PWLAN_OPCODE_VALUE_TYPE);
  using Notify = DWORD(WINAPI*)(HANDLE, DWORD, BOOL, WLAN_NOTIFICATION_CALLBACK, PVOID, PVOID, PDWORD);
  using Free = VOID(WINAPI*)(PVOID);
  using Speed = DWORD(*)(const GUID*, uint64_t*, uint64_t*) noexcept;
  Open open = nullptr; Close close = nullptr; Enum enumerate = nullptr; Set set = nullptr;
  Query query = nullptr; Notify notify = nullptr; Free free = nullptr; Speed speed = nullptr;
};

// While a stream runs on a PC that is on Wi-Fi: each connected Wi-Fi adapter
// is told that media is streaming (wlan_intf_opcode_media_streaming_mode) and
// that it should not scan for networks in the background
// (wlan_intf_opcode_background_scan_enabled), through Windows' own WLAN API
// (WlanSetInterface). An adapter that scans leaves its channel for a moment,
// and what was sent meanwhile comes late in a burst; the Android app holds
// the Wi-Fi low-latency lock for the same reason (AndroidStreamWifi.kt).
//  - Windows keeps both only while the adapter is connected, and per client of
//    the API: Release sets them back and closes this client. An adapter that
//    connected again is set again at the next Touch.
//  - Nothing here is needed for a stream: without the WLAN service (a wired
//    PC, a server edition without wlanapi.dll), without a connected adapter or
//    when Windows refuses, the stream runs as before and mode() says which.
//  - Scans that still complete are counted, so the records show whether the
//    adapter kept scanning.
//  - What the link does is read as well (wlan-watch-v1): every 30 seconds the
//    channel, the signal and the link speed of the connected adapter; after a
//    scan, whether the two settings were still in force and what Windows'
//    location service was doing (location_use.h).
//  - Every call to the WLAN service is made by a thread of this class, the
//    settings too: a driver may take seconds to answer, and the thread that
//    calls Hold, Touch and Release draws the windows. A stream's thread ends
//    by itself after Release; the next one starts once it is through, so one
//    client at a time is open.
//  - Only calls that Windows does not tie to location consent are made: no
//    network name, no access point address, no MSM notifications
//    (learn.microsoft.com/windows/win32/nativewifi/wi-fi-access-location-changes).
// The window's thread calls Hold, Touch, Release and the readers, which never
// wait; Windows calls Notified on a thread of its own, which only sets flags
// and wakes this class' thread.
class WlanStreaming {
 public:
  // What mode() returns: no connected Wi-Fi adapter (or no WLAN service); both
  // settings taken by every connected adapter; one of them taken; none taken.
  enum Mode : int { kNoWifi = 0, kSet = 1, kPartly = 2, kRefused = 3 };
  using LocationReader = std::function<LocationUses()>;
  WlanStreaming() = default;
  // A test's own WLAN functions, location store and time between samples.
  WlanStreaming(const WlanFunctions& functions, LocationReader location, DWORD periodMs)
      : api_(functions), location_(std::move(location)), period_ms_(periodMs), given_(true) {}
  WlanStreaming(const WlanStreaming&) = delete;
  WlanStreaming& operator=(const WlanStreaming&) = delete;
  ~WlanStreaming() { Release(); }

  // A stream started. Again while held: nothing.
  void Hold() {
    if (run_ && !run_->ended_.load()) return;
    auto run = std::make_shared<Run>();
    if (!run->wake_ || !run->finished_) return;
    run->api_ = api_; run->given_ = given_; run->location_ = location_; run->period_ms_ = period_ms_; run->before_ = last_;
    // No thread: the stream runs without any of this. (The app is built with _HAS_EXCEPTIONS=0, where the
    // library ends the program instead of throwing, here as for every other thread of the app.)
    try { std::thread([run] { run->Work(); }).detach(); } catch (...) { return; }
    run_ = last_ = std::move(run);
  }
  // Every second while the stream runs: an adapter that connected since is set too.
  void Touch() { if (run_ && run_->Move(kWanted, kAsked)) SetEvent(run_->wake_); }
  // The stream ended.
  void Release() {
    if (!run_) return;
    run_->stop_ = true; SetEvent(run_->wake_);
    run_.reset();
  }
  // Tests: whether the last stream's thread has ended, waiting up to `ms`.
  bool Finished(DWORD ms) const { return !last_ || WaitForSingleObject(last_->finished_, ms) == WAIT_OBJECT_0; }
  bool held() const { return run_ && run_->open_.load(); }
  bool tried() const { return run_ && run_->answered_.load(); }  // mode() and error() say what came of Hold
  int mode() const { return run_ ? run_->mode_.load() : kNoWifi; }
  uint32_t error() const { return run_ ? run_->error_.load() : 0; }  // the Win32 code of what was refused last (0: nothing)
  // How long the WLAN service took to answer Hold (ms), once; -1: nothing new.
  int64_t TakeAnswerMs() { return run_ ? run_->answer_ms_.exchange(-1) : -1; }
  // Scans completed or failed since the last call (or Hold).
  uint64_t TakeScans() { return run_ ? run_->scans_.exchange(0) : 0; }

  // The connected adapter as last sampled; -1: not known (no connected adapter,
  // not sampled yet, or the driver does not say). `negDbm` is the signal as a
  // count below zero (58: -58 dBm), `mbps` the receive link speed.
  struct Link { int channel = -1, negDbm = -1, mbps = -1; };
  Link link() const { return run_ ? Link{run_->channel_.load(), run_->neg_dbm_.load(), run_->mbps_.load()} : Link{}; }
  // Since the last call: times an adapter connected anew; times the sampled
  // channel differed from the sample before (another access point or band).
  uint64_t TakeLinks() { return run_ ? run_->links_.exchange(0) : 0; }
  uint64_t TakeHops() { return run_ ? run_->hops_.exchange(0) : 0; }
  // Since the last call: times the two settings, taken before, were found no
  // longer in force on a connection that had not changed (they are set again
  // at the next Touch; at most three times in a row while they do not hold).
  uint64_t TakeRearms() { return run_ ? run_->rearms_.exchange(0) : 0; }
  // The newest scan of the connected adapter since the last call, once the
  // watching thread has looked (a moment after TakeScans counts it).
  //  set: what Windows reported for the two settings right after it: 0 both in
  //    force, 1 streaming mode not on, 2 background scans on, 3 both; -1 not told.
  //  location: LocationAtScan::Kind, with locationMs for kBegan; -1 the store
  //    could not be read.
  struct ScanRecord { int set = -1, location = -1; uint32_t locationMs = 0; };
  bool TakeScanRecord(ScanRecord& out) {
    const uint64_t word = run_ ? run_->record_.exchange(0) : 0;
    if (!word) return false;
    out.set = static_cast<int>(word >> 1 & 7) - 1;
    out.location = static_cast<int>(word >> 4 & 3) - 1;
    out.locationMs = static_cast<uint32_t>(word >> 8);
    return true;
  }

 private:
  // Whether the settings are to be set again: no; from the next Touch on; that Touch came and this class' thread has
  // not got to it yet. One value, so a sample that is being taken when the Touch comes counts nothing twice.
  enum Again : int { kNo = 0, kWanted = 1, kAsked = 2 };
  // One stream's client of the WLAN service: what its thread does, and what the window's thread reads of it.
  // The thread holds it, so a window that closes waits for nothing.
  struct Run {
    Run() = default;
    Run(const Run&) = delete;
    Run& operator=(const Run&) = delete;
    ~Run() { if (wake_) CloseHandle(wake_); if (finished_) CloseHandle(finished_); }

    bool Move(int from, int to) { return again_.compare_exchange_strong(from, to); }
    void Work() {
      if (before_) { WaitForSingleObject(before_->finished_, INFINITE); before_.reset(); }
      const ULONGLONG began = GetTickCount64();
      if (!stop_.load() && Open()) {
        // Scan results and connections of every adapter, from Windows' auto configuration.
        api_.notify(handle_, WLAN_NOTIFICATION_SOURCE_ACM, TRUE, &Run::Notified, this, nullptr, nullptr);
        Apply(true);
        Answered(began);
        Watch();
        Apply(false);
        open_ = false;
        api_.close(handle_, nullptr); handle_ = nullptr;
      } else Answered(began);
      ended_ = true;
      SetEvent(finished_);
    }
    void Answered(ULONGLONG began) { answer_ms_ = static_cast<int64_t>(GetTickCount64() - began); answered_ = true; }
    bool Open() {
      if (!given_) { uint32_t code = 0; if (!Service(api_, code)) { error_ = code; return false; } }
      DWORD version = 0;
      const DWORD result = api_.open(2, nullptr, &version, &handle_);
      if (result != ERROR_SUCCESS) { error_ = result; handle_ = nullptr; return false; }
      open_ = true;
      return true;
    }
    // wlanapi.dll is not on every Windows (server editions without the Wireless
    // LAN Service), so it is not imported: loaded from System32 when first needed, and kept.
    static bool Service(WlanFunctions& out, uint32_t& code) {
      struct Loaded { WlanFunctions found; uint32_t code = 0; bool ok = false; };
      static const Loaded loaded = [] {
        Loaded made;
        const HMODULE library = LoadLibraryExW(L"wlanapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!library) { made.code = GetLastError(); return made; }
        auto& found = made.found;
        found.open = reinterpret_cast<WlanFunctions::Open>(GetProcAddress(library, "WlanOpenHandle"));
        found.close = reinterpret_cast<WlanFunctions::Close>(GetProcAddress(library, "WlanCloseHandle"));
        found.enumerate = reinterpret_cast<WlanFunctions::Enum>(GetProcAddress(library, "WlanEnumInterfaces"));
        found.set = reinterpret_cast<WlanFunctions::Set>(GetProcAddress(library, "WlanSetInterface"));
        found.query = reinterpret_cast<WlanFunctions::Query>(GetProcAddress(library, "WlanQueryInterface"));
        found.notify = reinterpret_cast<WlanFunctions::Notify>(GetProcAddress(library, "WlanRegisterNotification"));
        found.free = reinterpret_cast<WlanFunctions::Free>(GetProcAddress(library, "WlanFreeMemory"));
        found.speed = &WlanAdapterLinkSpeed;
        made.ok = found.open && found.close && found.enumerate && found.set && found.notify && found.free;
        if (!made.ok) made.code = ERROR_PROC_NOT_FOUND;
        return made;
      }();
      out = loaded.found; code = loaded.code;
      return loaded.ok;
    }
    // `on`: streaming mode on and background scans off; otherwise both back.
    void Apply(bool on) {
      PWLAN_INTERFACE_INFO_LIST list = nullptr;
      const DWORD listed = api_.enumerate(handle_, nullptr, &list);
      if (listed != ERROR_SUCCESS || !list) { if (on) { error_ = listed; mode_ = kNoWifi; } return; }
      unsigned connected = 0, both = 0, one = 0; DWORD refused = ERROR_SUCCESS;
      for (DWORD n = 0; n < list->dwNumberOfItems; ++n) {
        const WLAN_INTERFACE_INFO& adapter = list->InterfaceInfo[n];
        if (adapter.isState != wlan_interface_state_connected) continue;
        ++connected;
        BOOL streaming = on ? TRUE : FALSE, scanning = on ? FALSE : TRUE;
        const DWORD first = api_.set(handle_, &adapter.InterfaceGuid, wlan_intf_opcode_media_streaming_mode, sizeof(streaming), &streaming, nullptr);
        const DWORD second = api_.set(handle_, &adapter.InterfaceGuid, wlan_intf_opcode_background_scan_enabled, sizeof(scanning), &scanning, nullptr);
        if (first == ERROR_SUCCESS && second == ERROR_SUCCESS) ++both; else if (first == ERROR_SUCCESS || second == ERROR_SUCCESS) ++one;
        if (first != ERROR_SUCCESS) refused = first; else if (second != ERROR_SUCCESS) refused = second;
      }
      api_.free(list);
      if (!on) return;
      error_ = refused;
      mode_ = !connected ? kNoWifi : both == connected ? kSet : both + one ? kPartly : kRefused;
    }
    static uint64_t FileTimeNow() {
      FILETIME now; GetSystemTimeAsFileTime(&now);
      return static_cast<uint64_t>(now.dwHighDateTime) << 32 | now.dwLowDateTime;
    }
    static VOID WINAPI Notified(PWLAN_NOTIFICATION_DATA data, PVOID context) {
      auto* self = static_cast<Run*>(context);
      if (!data || !self || data->NotificationSource != WLAN_NOTIFICATION_SOURCE_ACM) return;
      if (data->NotificationCode == wlan_notification_acm_scan_complete || data->NotificationCode == wlan_notification_acm_scan_fail) {
        ++self->scans_; self->scan_at_ = FileTimeNow();
      } else if (data->NotificationCode == wlan_notification_acm_connection_complete) {
        self->Move(kNo, kWanted); ++self->links_;
      } else return;
      if (self->wake_) SetEvent(self->wake_);
    }

    // The watching thread: a sample now and every period_ms_, and at once after
    // a scan or a new connection.
    void Watch() {
      uint32_t last = 0;  // the channel of the sample before
      unsigned lost = 0;  // times in a row the settings were set again and found off at the sample after
      while (!stop_.load()) {
        if (Move(kAsked, kNo)) Apply(true);
        GUID adapter{};
        const bool connected = Connected(adapter);
        const int set = Sample(connected ? &adapter : nullptr, last, lost);
        if (const uint64_t at = scan_at_.exchange(0)) Record(connected, set, at);
        WaitForSingleObject(wake_, period_ms_);
      }
    }
    // The first connected adapter.
    bool Connected(GUID& adapter) {
      PWLAN_INTERFACE_INFO_LIST list = nullptr;
      if (api_.enumerate(handle_, nullptr, &list) != ERROR_SUCCESS || !list) return false;
      bool found = false;
      for (DWORD n = 0; n < list->dwNumberOfItems && !found; ++n)
        if (list->InterfaceInfo[n].isState == wlan_interface_state_connected) { adapter = list->InterfaceInfo[n].InterfaceGuid; found = true; }
      api_.free(list);
      return found;
    }
    template <typename T> bool Read(const GUID* adapter, WLAN_INTF_OPCODE opcode, T& value) {
      DWORD size = 0; PVOID data = nullptr; WLAN_OPCODE_VALUE_TYPE type = wlan_opcode_value_type_invalid;
      if (api_.query(handle_, adapter, opcode, nullptr, &size, &data, &type) != ERROR_SUCCESS || !data) return false;
      const bool whole = size >= sizeof(T);
      if (whole) memcpy(&value, data, sizeof(T));
      api_.free(data);
      return whole;
    }
    // Returns what Windows reports for the two settings (ScanRecord::set).
    int Sample(const GUID* adapter, uint32_t& last, unsigned& lost) {
      int channel = -1, negDbm = -1, mbps = -1, set = -1;
      if (adapter) {
        ULONG number = 0; LONG rssi = 0;
        if (Read(adapter, wlan_intf_opcode_channel_number, number) && number >= 1 && number <= 1000) channel = static_cast<int>(number);
        if (Read(adapter, wlan_intf_opcode_rssi, rssi) && rssi < 0 && rssi >= -200) negDbm = static_cast<int>(-rssi);
        uint64_t receive = 0, transmit = 0;
        if (api_.speed && api_.speed(adapter, &receive, &transmit) == NO_ERROR && receive >= 500'000 && receive <= 100'000'000'000ull)
          mbps = static_cast<int>((receive + 500'000) / 1'000'000);
        if (channel > 0) { if (last && static_cast<uint32_t>(channel) != last) ++hops_; last = static_cast<uint32_t>(channel); }
      }
      channel_ = channel; neg_dbm_ = negDbm; mbps_ = mbps;
      if (adapter) {
        BOOL streaming = FALSE, scanning = FALSE;
        if (Read(adapter, wlan_intf_opcode_media_streaming_mode, streaming) && Read(adapter, wlan_intf_opcode_background_scan_enabled, scanning))
          set = (streaming ? 0 : 1) | (scanning ? 2 : 0);
        // Taken before and lost since (Windows drops both when the adapter leaves its network, and a driver may
        // on its own): the next Touch sets them again. A new connection already waiting for that Touch is not counted.
        // A driver that takes the call and still reports them off is asked kRearmsInARow times in a row and then
        // left alone, until a sample finds them in force again.
        if (set == 0) lost = 0;
        else if (set > 0 && mode_ == kSet && lost < kRearmsInARow && Move(kNo, kWanted)) { ++rearms_; ++lost; }
      }
      return set;
    }
    // After a scan that completed at `at` (a FILETIME). A scan of an adapter that
    // is not connected carries nothing of the stream: no record.
    void Record(bool connected, int set, uint64_t at) {
      if (!connected) return;
      int location = -1; uint32_t ms = 0;
      try {
        if (location_) {
          const LocationUses uses = location_();
          if (uses.readable) { const LocationAtScan found = LocationAtScanTime(uses.spans, at); location = found.kind; ms = found.ms; }
        }
      } catch (...) {}  // a reader that throws: the record says the store was not read
      // One word, so the window's thread takes a whole record:
      // 1 | (set + 1) << 1 (three bits) | (location + 1) << 4 (two bits) | ms << 8.
      record_ = 1ull | static_cast<uint64_t>(set + 1) << 1 | static_cast<uint64_t>(location + 1) << 4 | static_cast<uint64_t>(ms) << 8;
    }

    WlanFunctions api_;
    LocationReader location_;
    // Between samples: one for each 30 s window of the records. Seldom on purpose: the readings are there to
    // explain a freeze, and nothing is asked of a driver more often than that needs.
    DWORD period_ms_ = 30000;
    static constexpr unsigned kRearmsInARow = 3;
    bool given_ = false;  // api_ is a test's
    std::shared_ptr<Run> before_;  // the stream before this one, until its client is closed
    HANDLE handle_ = nullptr;
    HANDLE wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr), finished_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::atomic<bool> stop_{false}, open_{false}, answered_{false}, ended_{false};
    std::atomic<int64_t> answer_ms_{-1};
    std::atomic<int> mode_{kNoWifi};
    std::atomic<uint32_t> error_{0};
    std::atomic<uint64_t> scans_{0}, links_{0}, hops_{0}, rearms_{0};
    std::atomic<uint64_t> scan_at_{0};  // when the newest scan completed, until the watching thread takes it
    std::atomic<uint64_t> record_{0};
    std::atomic<int> channel_{-1}, neg_dbm_{-1}, mbps_{-1};
    std::atomic<int> again_{kNo};
  };
  WlanFunctions api_;
  LocationReader location_ = [] { return ReadLocationUses(); };
  DWORD period_ms_ = 30000;
  bool given_ = false;
  std::shared_ptr<Run> run_, last_;  // the stream that runs; the newest one, ended or not
};
}
#endif
