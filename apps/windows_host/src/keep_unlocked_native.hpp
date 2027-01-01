#pragma once
// keep-unlocked-v1 (keep_unlocked.hpp holds every decision): the calls to Windows.
//
// Who writes, and why: the service, as SYSTEM, for the power plan and for the signed-in user's two values. Windows reads
// those from the registry when it is about to lock, so nothing has to run in the user's session; and a user who has signed
// out or another one who is at the computer now can be put right without them. A user's own settings are opened one step at a
// time and no registry link in them is followed: SYSTEM never writes where a user points it.
//
// MULTITAP_HOST_PRODUCT is set for MultitapHost.exe and MultitapHostTool.exe only (CMakeLists.txt). In every other program,
// all the tests among them, this file has no call that reads or writes a setting: nativeAccess() is empty there, and
// KeepUnlocked does nothing with an empty one. keep_unlocked_test.cpp checks both.
#include "keep_unlocked_store.hpp"
#ifdef MULTITAP_HOST_PRODUCT
#include <powrprof.h>
#include <sddl.h>
#include <wtsapi32.h>
#include <map>
#pragma comment(lib, "powrprof.lib")
#endif

namespace host::unlocked {
#ifdef MULTITAP_HOST_PRODUCT
// "Require a password on wakeup" (alias CONSOLELOCK; a setting that belongs to no group of its own).
inline constexpr GUID wakeSetting{0x0e796bdb, 0x100d, 0x47d6, {0xa2, 0xd5, 0xf7, 0xd2, 0xda, 0xa5, 0x1f, 0x51}};
inline constexpr GUID wakeGroup{0xfea3413e, 0x7e05, 0x4911, {0x9a, 0x71, 0x70, 0x03, 0x31, 0xf1, 0xc2, 0x94}};
inline constexpr GUID displaySetting{0x6fe69556, 0x704a, 0x47a0, {0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47}};
inline constexpr wchar_t wakePolicyKey[] = L"SOFTWARE\\Policies\\Microsoft\\Power\\PowerSettings\\0e796bdb-100d-47d6-a2d5-f7d2daa51f51";
inline constexpr wchar_t plansKey[] = L"SYSTEM\\CurrentControlSet\\Control\\Power\\User\\PowerSchemes\\";

struct RegistryKey {
  HKEY value = nullptr; RegistryKey() = default; ~RegistryKey() { close(); } RegistryKey(const RegistryKey&) = delete; RegistryKey& operator=(const RegistryKey&) = delete;
  void close() { if (value) RegCloseKey(value); value = nullptr; }
  void take(HKEY next) { close(); value = next; }
};
// Opens `path` below HKEY_USERS step by step; a link on the way is refused.
inline LSTATUS openUserKey(const std::vector<std::wstring>& path, REGSAM rights, RegistryKey& out) {
  for (size_t i = 0; i < path.size(); ++i) {
    HKEY next = nullptr; const auto error = RegOpenKeyExW(out.value ? out.value : HKEY_USERS, path[i].c_str(), REG_OPTION_OPEN_LINK, KEY_QUERY_VALUE | KEY_ENUMERATE_SUB_KEYS | (i + 1 == path.size() ? rights : 0), &next);
    if (error) { out.close(); return error; }
    out.take(next); DWORD type = 0;
    if (!RegQueryValueExW(next, L"SymbolicLinkValue", nullptr, &type, nullptr, nullptr) && type == REG_LINK) { out.close(); return ERROR_STOPPED_ON_SYMLINK; }
  }
  return out.value ? ERROR_SUCCESS : ERROR_INVALID_PARAMETER;
}
inline UserRead readValue(HKEY key, const wchar_t* name) {
  BYTE data[valueBytes]{}; DWORD size = sizeof(data), type = 0; const auto error = RegQueryValueExW(key, name, nullptr, &type, data, &size);
  if (error == ERROR_FILE_NOT_FOUND) return {};
  if (error) return {uint32_t(error), {}};
  return {0, Value{type, std::string(reinterpret_cast<const char*>(data), size)}};
}
// A program's path may be longer than a value the Host keeps: only whether there is one counts.
inline Held shortValue(HKEY key, const wchar_t* name) {
  DWORD type = 0, size = 0; if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &size)) return {};
  return size > valueBytes ? Value{type, std::string(valueBytes, ' ')} : readValue(key, name).value;
}
inline const wchar_t* valueName(uint32_t setting) { return setting == away ? L"DelayLockInterval" : L"ScreenSaverIsSecure"; }
inline uint32_t machineNumber(const wchar_t* key, const wchar_t* name, bool* present = nullptr) {
  DWORD value = 0, size = sizeof(value); const bool found = RegGetValueW(HKEY_LOCAL_MACHINE, key, name, RRF_RT_REG_DWORD | RRF_SUBKEY_WOW6464KEY, nullptr, &value, &size) == ERROR_SUCCESS;
  if (present) *present = found; return found ? uint32_t(value) : 0;
}

// Where a user's settings are: HKEY_USERS\<SID> while Windows has them loaded. While the Host is being removed a user who
// has signed out has no later sign-in to wait for: theirs are loaded from the profile for that moment, and let go again.
class UserHives {
 public:
  explicit UserHives(bool load) : load_(load) {}
  ~UserHives() { for (const auto& [sid, name] : loaded_) RegUnLoadKeyW(HKEY_USERS, name.c_str()); }
  UserHives(const UserHives&) = delete; UserHives& operator=(const UserHives&) = delete;
  std::wstring root(const std::string& sid) const { const auto found = loaded_.find(sid); return found == loaded_.end() ? wide(sid) : found->second; }
  std::vector<std::wstring> desktop(const std::string& sid) const { return {root(sid), L"Control Panel", L"Desktop"}; }
  bool reach(const std::string& sid) {
    if (!userSid(sid)) return false;
    { RegistryKey key; if (!openUserKey({root(sid)}, 0, key)) return true; }
    return load_ && mount(sid);
  }
 private:
  static bool privilege(const wchar_t* name) {
    HANDLE raw = nullptr; if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &raw)) return false; const WinHandle token(raw);
    TOKEN_PRIVILEGES wanted{}; wanted.PrivilegeCount = 1; wanted.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    return LookupPrivilegeValueW(nullptr, name, &wanted.Privileges[0].Luid) && AdjustTokenPrivileges(token.value, FALSE, &wanted, 0, nullptr, nullptr) && GetLastError() == ERROR_SUCCESS;
  }
  bool mount(const std::string& sid) {
    wchar_t folder[MAX_PATH]{}; DWORD size = sizeof(folder);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, (L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList\\" + wide(sid)).c_str(), L"ProfileImagePath", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, folder, &size) != ERROR_SUCCESS) return false;
    const auto file = std::filesystem::path(folder) / L"NTUSER.DAT"; const auto attributes = GetFileAttributesW(file.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) return false;
    const auto name = L"MultitapHostRemoval-" + std::to_wstring(loaded_.size());
    if (!privilege(SE_BACKUP_NAME) || !privilege(SE_RESTORE_NAME) || RegLoadKeyW(HKEY_USERS, name.c_str(), file.c_str()) != ERROR_SUCCESS) return false;
    loaded_[sid] = name; return true;
  }
  bool load_; std::map<std::string, std::wstring> loaded_;
};

inline std::string planText(const GUID& id) {
  char out[37]{}; snprintf(out, sizeof(out), "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", id.Data1, id.Data2, id.Data3, id.Data4[0], id.Data4[1], id.Data4[2], id.Data4[3], id.Data4[4], id.Data4[5], id.Data4[6], id.Data4[7]);
  return out;
}
inline bool planGuid(const std::string& id, GUID& out) { return planId(id) && SUCCEEDED(CLSIDFromString((L"{" + wide(id) + L"}").c_str(), &out)); }
inline std::string activePlan() { GUID* id = nullptr; if (PowerGetActiveScheme(nullptr, &id) || !id) return {}; const auto out = planText(*id); LocalFree(id); return out; }
// The SID of whoever is signed in at the computer itself. Only the service may ask.
inline std::string consoleUser() {
  const DWORD session = WTSGetActiveConsoleSessionId(); HANDLE raw = nullptr; if (session == 0xFFFFFFFF || !WTSQueryUserToken(session, &raw)) return {};
  const WinHandle token(raw); DWORD size = 0; GetTokenInformation(token.value, TokenUser, nullptr, 0, &size); if (!size) return {}; std::vector<BYTE> bytes(size);
  LPWSTR text = nullptr; if (!GetTokenInformation(token.value, TokenUser, bytes.data(), size, &size) || !ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(bytes.data())->User.Sid, &text)) return {};
  std::string out; for (const wchar_t* c = text; *c; ++c) out += char(*c); LocalFree(text); return out;
}
inline Policies machinePolicies(const std::shared_ptr<UserHives>& hives, const std::string& sid) {
  Policies out;
  for (const bool battery : {false, true}) {
    bool present = false; const auto value = machineNumber(wakePolicyKey, battery ? L"DCSettingIndex" : L"ACSettingIndex", &present);
    if (present) out.decided |= battery ? wakeBattery : wakeMains; if (value) out.locks |= battery ? policyBattery : policyMains;
  }
  if (machineNumber(L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System", L"InactivityTimeoutSecs")) out.locks |= policyIdle;
  if (machineNumber(L"SYSTEM\\CurrentControlSet\\Control\\EAS\\Policies", L"7")) out.locks |= policyDevice;
  if (userSid(sid)) {
    RegistryKey rule, own; const bool ruled = !openUserKey({hives->root(sid), L"Software", L"Policies", L"Microsoft", L"Windows", L"Control Panel", L"Desktop"}, 0, rule);
    const auto secure = ruled ? readValue(rule.value, L"ScreenSaverIsSecure").value : Held{};
    if (secure) {
      out.decided |= saver; (void)openUserKey(hives->desktop(sid), 0, own);
      const auto effective = [&](const wchar_t* name) -> Held { for (const HKEY key : {rule.value, own.value}) if (key) if (const auto found = shortValue(key, name)) return found; return {}; };
      if (saverLocks(secure, effective(L"ScreenSaveActive"), effective(L"SCRNSAVE.EXE"))) out.locks |= policySaver;
    }
  }
  return out;
}
inline Access nativeAccess(bool removal = false) {
  const auto hives = std::make_shared<UserHives>(removal);
  Access out;
  out.plan = activePlan;
  out.wake = [](const std::string& plan, bool battery) -> WakeRead {
    GUID id{}; if (!planGuid(plan, id)) return {ERROR_INVALID_PARAMETER, 0};
    // Windows answers with its default for a plan that does not exist any more.
    RegistryKey there; HKEY key = nullptr; if (const auto gone = RegOpenKeyExW(HKEY_LOCAL_MACHINE, (plansKey + wide(plan)).c_str(), 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key)) return {uint32_t(gone), 0};
    there.take(key); DWORD value = 0; const DWORD error = (battery ? PowerReadDCValueIndex : PowerReadACValueIndex)(nullptr, &id, &wakeGroup, &wakeSetting, &value); return {error, value};
  };
  out.setWake = [](const std::string& plan, bool battery, uint32_t value) -> uint32_t {
    GUID id{}; if (!planGuid(plan, id)) return ERROR_INVALID_PARAMETER;
    return battery ? PowerWriteDCValueIndex(nullptr, &id, &wakeGroup, &wakeSetting, value) : PowerWriteACValueIndex(nullptr, &id, &wakeGroup, &wakeSetting, value);
  };
  out.usePlan = [](const std::string& plan) -> uint32_t { GUID id{}; if (activePlan() != plan || !planGuid(plan, id)) return 0; return PowerSetActiveScheme(nullptr, &id); };
  out.user = consoleUser;
  out.reach = [hives](const std::string& sid) { return hives->reach(sid); };
  out.read = [hives](const std::string& sid, uint32_t setting) -> UserRead { RegistryKey key; if (const auto error = openUserKey(hives->desktop(sid), 0, key)) return {uint32_t(error), {}}; return readValue(key.value, valueName(setting)); };
  out.write = [hives](const std::string& sid, uint32_t setting, const Held& value) -> uint32_t {
    RegistryKey key; if (const auto error = openUserKey(hives->desktop(sid), KEY_SET_VALUE, key)) return uint32_t(error);
    if (value) return uint32_t(RegSetValueExW(key.value, valueName(setting), 0, value->type, reinterpret_cast<const BYTE*>(value->data.data()), DWORD(value->data.size())));
    const auto error = RegDeleteValueW(key.value, valueName(setting)); return error == ERROR_FILE_NOT_FOUND ? 0 : uint32_t(error);
  };
  out.policies = [hives](const std::string& sid) { return machinePolicies(hives, sid); };
  out.flush = [hives](const std::string& sid) -> uint32_t {
    RegistryKey key; HKEY plans = nullptr;
    if (sid.empty()) { if (const auto error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, plansKey, 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &plans)) return uint32_t(error); key.take(plans); }
    else if (const auto error = openUserKey(hives->desktop(sid), 0, key)) return uint32_t(error);
    return uint32_t(RegFlushKey(key.value));
  };
  out.saverAsks = [hives](const std::string& sid) { RegistryKey key; return !openUserKey(hives->desktop(sid), 0, key) && saverLocks(readValue(key.value, valueName(saver)).value, shortValue(key.value, L"ScreenSaveActive"), shortValue(key.value, L"SCRNSAVE.EXE")); };
  out.choice = loadChoice; out.choose = saveChoice; out.load = [] { return loadStateFile(statePath()); }; out.save = [](const std::string& bytes) { saveStateFile(statePath(), bytes); };
  out.record = recordRow; return out;
}

// What Windows tells on its own threads. The registrations last as long as the service's process.
inline ULONG CALLBACK powerTold(PVOID context, ULONG type, PVOID setting) {
  auto& watch = *static_cast<Watch*>(context); const auto now = GetTickCount64();
  if (type == PBT_APMRESUMEAUTOMATIC) watch.woke(now);
  const auto* change = static_cast<const POWERBROADCAST_SETTING*>(setting);
  if (type != PBT_POWERSETTINGCHANGE || !change || change->DataLength < sizeof(DWORD)) return ERROR_SUCCESS;
  DWORD value = 0; memcpy(&value, change->Data, sizeof(value));
  if (change->PowerSetting == displaySetting) watch.display(value, now); else if (change->PowerSetting == wakeSetting) watch.wakeAsks(value);
  return ERROR_SUCCESS;
}
inline void listen(Watch& watch) {
  static DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS to{}; to.Callback = powerTold; to.Context = &watch; static HPOWERNOTIFY held[3]{};
  if (held[0]) return;
  (void)PowerSettingRegisterNotification(&displaySetting, DEVICE_NOTIFY_CALLBACK, &to, &held[0]);
  (void)PowerSettingRegisterNotification(&wakeSetting, DEVICE_NOTIFY_CALLBACK, &to, &held[1]);
  (void)PowerRegisterSuspendResumeNotification(DEVICE_NOTIFY_CALLBACK, &to, &held[2]);
}
#else
inline Access nativeAccess(bool = false) { return {}; }
inline void listen(Watch&) {}
#endif

// The service's one. Its watch is never destroyed: Windows may still be telling it something while the process ends.
inline Watch& serviceWatch() { static Watch* const watch = new Watch; return *watch; }
inline Guard& serviceGuard() { static Guard guard(nativeAccess(), serviceWatch()); return guard; }
// For the Host's removal (host_removal_native.hpp): true when nothing is left to be put back.
inline bool putBackForRemoval() { return KeepUnlocked(nativeAccess(true)).remove(); }
}
