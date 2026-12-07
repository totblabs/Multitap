#ifndef MULTITAP_LOCATION_USE_H_
#define MULTITAP_LOCATION_USE_H_
#include <windows.h>
#include <cstdint>
#include <vector>
namespace multitap {
// When programs on this PC last used Windows' location service, as Windows
// itself keeps it for its privacy page: under
//   ...\CapabilityAccessManager\ConsentStore\location
// one key per packaged app and, under NonPackaged, one per program path, each
// with LastUsedTimeStart and LastUsedTimeStop (a FILETIME as REG_QWORD; a stop
// that is zero or older than the start is a use still going on).
//
// Why a streaming client reads it: a Wi-Fi scan takes the adapter off its
// channel for up to a second, and Windows scans when a program asks it where
// the PC is (and, from Windows 11 24H2, records a program's own scan request
// as a use of location). A scan that follows such a use by seconds names the
// kind of cause, which the WLAN API does not.
//
// Only the two times of each key are read. No key name (which program) is
// read into memory, kept or reported, and nothing here asks Windows for a
// position or for consent: these are plain registry reads.
struct LocationUseSpan { uint64_t start = 0, stop = 0; };
struct LocationUses {
  bool readable = false;              // a store was opened
  std::vector<LocationUseSpan> spans; // one per key with a recorded start
};

constexpr wchar_t kLocationUseStore[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore\\location";

// Keys read per level; a store this full is cut, not walked for long.
constexpr DWORD kLocationMostKeys = 1024;

// Adds the uses recorded under root\path (and its NonPackaged key). A missing
// key leaves `out` as it was.
inline void ReadLocationUses(HKEY root, const wchar_t* path, LocationUses& out) {
  HKEY store = nullptr;
  if (RegOpenKeyExW(root, path, 0, KEY_READ, &store) != ERROR_SUCCESS) return;
  out.readable = true;
  const auto level = [&out](HKEY key) {
    for (DWORD index = 0; index < kLocationMostKeys; ++index) {
      wchar_t name[256]; DWORD length = ARRAYSIZE(name);
      const LONG next = RegEnumKeyExW(key, index, name, &length, nullptr, nullptr, nullptr, nullptr);
      if (next == ERROR_NO_MORE_ITEMS) break;
      if (next != ERROR_SUCCESS) continue;  // a longer name than any Windows writes here: passed over
      uint64_t start = 0, stop = 0; DWORD size = sizeof(start);
      if (RegGetValueW(key, name, L"LastUsedTimeStart", RRF_RT_REG_QWORD, nullptr, &start, &size) != ERROR_SUCCESS || !start) continue;
      size = sizeof(stop);
      if (RegGetValueW(key, name, L"LastUsedTimeStop", RRF_RT_REG_QWORD, nullptr, &stop, &size) != ERROR_SUCCESS) stop = 0;
      out.spans.push_back({start, stop});
    }
  };
  level(store);
  HKEY programs = nullptr;
  if (RegOpenKeyExW(store, L"NonPackaged", 0, KEY_READ, &programs) == ERROR_SUCCESS) { level(programs); RegCloseKey(programs); }
  RegCloseKey(store);
}

// This user's store and the machine's.
inline LocationUses ReadLocationUses() {
  LocationUses uses;
  ReadLocationUses(HKEY_CURRENT_USER, kLocationUseStore, uses);
  ReadLocationUses(HKEY_LOCAL_MACHINE, kLocationUseStore, uses);
  return uses;
}

// What the location service was doing when a scan completed at `scan` (a
// FILETIME): a use began in the minute before it (`ms` before, the newest
// one), or one that began earlier was still going on, or neither.
struct LocationAtScan {
  enum Kind : int { kNone = 0, kBegan = 1, kInUse = 2 };
  int kind = kNone;
  uint32_t ms = 0;
};
constexpr uint64_t kLocationBeganWithin = 60ull * 10'000'000;  // a minute, in FILETIME units
inline LocationAtScan LocationAtScanTime(const std::vector<LocationUseSpan>& spans, uint64_t scan) {
  LocationAtScan at;
  uint64_t newest = 0; bool going = false;
  for (const LocationUseSpan& span : spans) {
    if (!span.start || span.start > scan) continue;  // a use that began after the scan did not ask for it
    if (scan - span.start <= kLocationBeganWithin) { if (span.start > newest) newest = span.start; }
    else if (span.stop < span.start || span.stop >= scan) going = true;
  }
  if (newest) { at.kind = LocationAtScan::kBegan; at.ms = static_cast<uint32_t>((scan - newest) / 10'000); }
  else if (going) at.kind = LocationAtScan::kInUse;
  return at;
}
}
#endif
