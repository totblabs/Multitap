#pragma once
// The VM's name as the broker knows it (the Proxmox / administrator name the
// clients show, e.g. "Design-01"). The broker sends it in
// host.capabilities.ack as desktopName; the service keeps it here so Host
// settings can title the overview with it instead of the desktop id.
// A missing or unreadable file means "unknown": the settings
// screen then shows the desktop id as before.
//
// desktop-now-v1: which desktop this registration belongs to now. The id a
// Host was approved with says what it is (pve-... a VM, pc-... a local PC),
// and a desktop that changes its kind gets another one (server/src/
// desktop-kind.mjs) while the Host keeps its registration. The broker names
// the present id in the same answer; the settings show that one. Kept only
// while it differs, together with the id it was approved with: another
// registration has nothing to do with it.
#include "pending_connection.hpp"
#include "support.hpp"
#include <fstream>
#include <string>

namespace host {
inline std::filesystem::path desktopNamePath() { return machineDirectory() / L"private" / L"desktop-name.txt"; }

// UTF-8, 1..240 bytes (the broker caps names at 80 characters), no control characters.
inline bool validDesktopName(const std::string& value) {
  if (value.empty() || value.size() > 240) return false;
  for (const unsigned char c : value) if (c < 0x20 || c == 0x7f) return false;
  return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), int(value.size()), nullptr, 0) > 0;
}

inline std::string readDesktopName() noexcept {
  try {
    const auto path = desktopNamePath();
    if (!trustedMachineFile(path)) return {};
    std::ifstream file(path, std::ios::binary);
    std::string value(256, '\0');
    file.read(value.data(), std::streamsize(value.size()));
    value.resize(size_t(file.gcount()));
    return validDesktopName(value) ? value : std::string();
  } catch (...) { return {}; }
}

// Temporary file, then an atomic replace inside the SYSTEM/Administrators-only folder.
inline void writeDesktopText(const std::filesystem::path& path, const std::string& value) {
  prepareMachineDirectory();
  const auto temporary = path.wstring() + temporarySuffix();
  HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
  winCheck(file != INVALID_HANDLE_VALUE, "Create desktop name file");
  DWORD written = 0;
  const BOOL saved = WriteFile(file, value.data(), DWORD(value.size()), &written, nullptr) && written == value.size() && FlushFileBuffers(file);
  CloseHandle(file);
  if (!saved || !MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    DeleteFileW(temporary.c_str());
    winCheck(FALSE, "Save desktop name");
  }
}
// Writes only a valid name that differs from the kept one.
inline void saveDesktopName(const std::string& value) {
  if (!validDesktopName(value) || readDesktopName() == value) return;
  writeDesktopText(desktopNamePath(), value);
}

inline std::filesystem::path desktopNowPath() { return machineDirectory() / L"private" / L"desktop-now.txt"; }
// kept: "<the id it was approved with> <the present id>". Anything else, or a note about another registration, says nothing.
inline std::string presentDesktopId(const std::string& approved, const std::string& kept) {
  const auto space = kept.find(' ');
  if (approved.empty() || space == std::string::npos || kept.substr(0, space) != approved) return approved;
  const auto now = kept.substr(space + 1);
  return connectionDesktopId(now) ? now : approved;
}
// What to keep when the broker names `now`; nothing when that is known already or is no id.
inline std::optional<std::string> desktopNowNote(const std::string& approved, const std::string& kept, const std::string& now) {
  if (!connectionDesktopId(approved) || !connectionDesktopId(now) || presentDesktopId(approved, kept) == now) return {};
  return approved + ' ' + now;
}
inline std::string readDesktopNow() noexcept {
  try {
    const auto path = desktopNowPath();
    if (!trustedMachineFile(path)) return {};
    std::ifstream file(path, std::ios::binary);
    std::string value(256, '\0');
    file.read(value.data(), std::streamsize(value.size()));
    value.resize(size_t(file.gcount()));
    return value;
  } catch (...) { return {}; }
}
inline void saveDesktopNow(const std::string& approved, const std::string& now) {
  if (const auto note = desktopNowNote(approved, readDesktopNow(), now)) writeDesktopText(desktopNowPath(), *note);
}
}  // namespace host
