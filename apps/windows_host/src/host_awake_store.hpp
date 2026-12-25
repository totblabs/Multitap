#pragma once
// host-awake-v1: the file the service's start takes the "절전하지 않기" choice from (host_power.hpp, HostAwake).
// One line in the Host's private folder (SYSTEM and Administrators only). A file that is missing, not the Host's
// own, or not exactly what the Host writes is no choice: the computer then sleeps as Windows is set to.
#include "native_display_journal.hpp"
#include "host_power.hpp"

namespace host {
inline std::optional<bool> loadHostAwakeFile(const std::filesystem::path& path) {
  try {
    const auto bytes = readNativeJournalFile(path, trustedPrivateFile, 64);
    return bytes ? hostAwakeParse(*bytes) : std::nullopt;
  } catch (...) { return {}; }
}
// Throws when the file was not written; what was there before is then still there.
inline void saveHostAwakeFile(const std::filesystem::path& path, bool on) {
  const auto bytes = hostAwakeBytes(on);
  if (!trustedPrivateFile(path.parent_path()) || !writePrivateFile(path, bytes.data(), DWORD(bytes.size()))) throw std::runtime_error("host_awake_save_failed");
}
inline std::filesystem::path hostAwakePath() { return machineDirectory() / L"private" / L"host-awake.json"; }
// The real file, for the service and for Host settings (settings_rpc.hpp).
inline std::optional<bool> loadHostAwake() { return loadHostAwakeFile(hostAwakePath()); }
inline void saveHostAwake(bool on) {
  // A registered Host has its private folder; one that lost it gets it back as every private file's writer makes it.
  if (GetFileAttributesW(hostAwakePath().parent_path().c_str()) == INVALID_FILE_ATTRIBUTES) prepareMachineDirectory();
  saveHostAwakeFile(hostAwakePath(), on);
}
// The service's one HostAwake, on the real file and the real request to Windows.
inline HostAwake& serviceHostAwake() {
  static HostAwake awake({windowsAwakeRequest, loadHostAwake, saveHostAwake});
  return awake;
}
}
