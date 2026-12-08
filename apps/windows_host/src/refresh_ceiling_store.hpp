#pragma once
// refresh-ceiling-v1: the file a service start takes the last measured frame rate from (refresh_ceiling.hpp).
// One line in the Host's private folder (SYSTEM and Administrators only). A file that is missing, not the Host's
// own, or not exactly what the Host writes is no answer; the Host then measures as a Host without the file does.
#include "native_display_journal.hpp"
#include "refresh_ceiling.hpp"

namespace host {
inline std::optional<RefreshCeiling::Saved> loadRefreshCeilingFile(const std::filesystem::path& path) {
  try {
    const auto bytes = readNativeJournalFile(path, trustedPrivateFile, 256);
    return bytes ? RefreshCeiling::parse(*bytes) : std::nullopt;
  } catch (...) { return {}; }
}
// Throws when the file was not written; what was there before is then still there.
inline void saveRefreshCeilingFile(const std::filesystem::path& path, const RefreshCeiling::Saved& saved) {
  const auto bytes = RefreshCeiling::bytes(saved);
  if (RefreshCeiling::parse(bytes) != std::optional(saved)) throw std::runtime_error("refresh_ceiling_invalid");
  if (!trustedPrivateFile(path.parent_path()) || !writePrivateFile(path, bytes.data(), DWORD(bytes.size()))) throw std::runtime_error("refresh_ceiling_save_failed");
}
inline std::filesystem::path refreshCeilingPath() { return machineDirectory() / L"private" / L"stream-refresh.json"; }
inline std::optional<RefreshCeiling::Saved> loadRefreshCeiling() { return loadRefreshCeilingFile(refreshCeilingPath()); }
inline void saveRefreshCeiling(const RefreshCeiling::Saved& saved) {
  // A registered Host has its private folder; one that lost it gets it back as every private file's writer makes it.
  if (GetFileAttributesW(refreshCeilingPath().parent_path().c_str()) == INVALID_FILE_ATTRIBUTES) prepareMachineDirectory();
  saveRefreshCeilingFile(refreshCeilingPath(), saved);
}
}
