#pragma once
// virtual-speaker-v1: the file by which the service knows, also after an update or a restart of Windows, that this desktop needed
// the Host's speaker. One line in the Host's private folder (SYSTEM and Administrators only); a file that is missing, not the
// Host's own or not exactly what the Host writes is a desktop that did not. Losing it costs one stream its first seconds of sound.
#include "native_display_journal.hpp"

namespace host {
inline std::string speakerNeededBytes(bool needed) { return std::string("{\"needed\":") + (needed ? "true" : "false") + '}'; }
inline bool loadSpeakerNeededFile(const std::filesystem::path& path) {
  try { const auto bytes = readNativeJournalFile(path, trustedPrivateFile, 64); return bytes && *bytes == speakerNeededBytes(true); } catch (...) { return false; }
}
// Throws when the file was not written; what was there before is then still there.
inline void saveSpeakerNeededFile(const std::filesystem::path& path, bool needed) {
  const auto bytes = speakerNeededBytes(needed);
  if (!trustedPrivateFile(path.parent_path()) || !writePrivateFile(path, bytes.data(), DWORD(bytes.size()))) throw std::runtime_error("virtual_speaker_save_failed");
}
inline std::filesystem::path speakerNeededPath() { return machineDirectory() / L"private" / L"virtual-speaker.json"; }
// The real file, for the service.
inline bool loadSpeakerNeeded() { return loadSpeakerNeededFile(speakerNeededPath()); }
inline void saveSpeakerNeeded(bool needed) {
  // A Host that lost its private folder gets it back as every private file's writer makes it.
  if (GetFileAttributesW(speakerNeededPath().parent_path().c_str()) == INVALID_FILE_ATTRIBUTES) prepareMachineDirectory();
  saveSpeakerNeededFile(speakerNeededPath(), needed);
}
}  // namespace host
