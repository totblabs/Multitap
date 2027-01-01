#pragma once
// keep-unlocked-v1 (keep_unlocked.hpp): its two files in the Host's private folder (SYSTEM and Administrators only).
//   keep-unlocked.json        the choice, one line, written by Host settings
//   keep-unlocked-state.json  what stood in Windows before, written by the service alone: Host settings only reads it, so a
//                             new choice can never cost what has to be put back
// A choice that is missing or not exactly what the Host writes is no choice: Windows then locks as it is set to. A record
// that is there and cannot be read is an error, never an empty one.
#include "keep_unlocked.hpp"
#include "native_display_journal.hpp"
#include "service_configuration_change.hpp"
#include <thread>

namespace host::unlocked {
inline std::string choiceBytes(bool on) { return on ? "{\"unlocked\":true}" : "{\"unlocked\":false}"; }
inline std::optional<bool> choiceParse(const std::string& bytes) {
  if (bytes == choiceBytes(true)) return true;
  if (bytes == choiceBytes(false)) return false;
  return {};
}
inline std::optional<bool> loadChoiceFile(const std::filesystem::path& path) {
  try { const auto bytes = readNativeJournalFile(path, trustedPrivateFile, 64); return bytes ? choiceParse(*bytes) : std::nullopt; } catch (...) { return {}; }
}
// Both throw when the file was not written; what was there before is then still there. Windows does not replace a file that
// another program is reading just then, as Host settings reads the record while it waits for it: tried for half a second.
inline void saveFile(const std::filesystem::path& path, const std::string& bytes, const char* failure) {
  for (int left = 10; trustedPrivateFile(path.parent_path()); Sleep(50)) { if (writePrivateFile(path, bytes.data(), DWORD(bytes.size()))) return; if (!--left) break; }
  throw std::runtime_error(failure);
}
inline void saveChoiceFile(const std::filesystem::path& path, bool on) { saveFile(path, choiceBytes(on), "host_keep_unlocked_save_failed"); }
// A Host that was never registered has no private folder yet, and so nothing to put back.
inline std::optional<std::string> loadStateFile(const std::filesystem::path& path) {
  if (GetFileAttributesW(path.parent_path().c_str()) == INVALID_FILE_ATTRIBUTES) return {};
  return readNativeJournalFile(path, trustedPrivateFile, stateBytes);
}
inline void saveStateFile(const std::filesystem::path& path, const std::string& bytes) {
  if (bytes.size() > stateBytes) throw std::runtime_error("keep_unlocked_state_too_large");
  saveFile(path, bytes, "keep_unlocked_state_save_failed");
}
inline std::filesystem::path choicePath() { return machineDirectory() / L"private" / L"keep-unlocked.json"; }
inline std::filesystem::path statePath() { return machineDirectory() / L"private" / L"keep-unlocked-state.json"; }

// ---- Host settings (서버 연결 > 자동으로 잠그지 않기) -------------------------
inline std::optional<bool> loadChoice() { return loadChoiceFile(choicePath()); }
inline void saveChoice(bool on) {
  if (GetFileAttributesW(choicePath().parent_path().c_str()) == INVALID_FILE_ATTRIBUTES) prepareMachineDirectory();
  saveChoiceFile(choicePath(), on);
}
// The service may be replacing the record just then.
inline std::optional<State> loadState() { auto out = stateOf([] { return loadStateFile(statePath()); }); for (int left = 3; !out && left; --left) { Sleep(30); out = stateOf([] { return loadStateFile(statePath()); }); } return out; }
// The choice as the file says it and what became of it. Only an administrator can read the private folder: anybody else is
// told nothing, not "off".
inline std::string status(bool administrator, const std::function<std::optional<bool>()>& choice, const std::function<std::optional<State>()>& state) {
  if (!administrator) return "{\"enabled\":null}";
  std::optional<bool> saved; try { saved = choice(); } catch (...) { saved.reset(); }
  const bool on = saved.value_or(false);
  return std::string("{\"enabled\":") + (on ? "true" : "false") + ",\"state\":\"" + stateWord(on, state()) + "\"}";
}
// A change of the choice: the file is written, the service is told (control 129) and does the rest. The answer waits a moment
// for what became of it, so the window can say so at once; `again` is false when it has waited long enough.
template<class Save, class Refresh, class LoadState, class Again>
std::string rpc(const Json& request, Save&& save, Refresh&& refresh, LoadState&& state, Again&& again) {
  const auto* fields = std::get_if<Json::Object>(&request.value); const auto* on = std::get_if<bool>(&request.get("enabled").value);
  if (!fields || fields->size() != 2 || !on) throw std::runtime_error("invalid_request");
  const bool told = applyThenRequestCapabilities([&] { save(*on); }, std::forward<Refresh>(refresh));
  auto seen = state();
  while (told && (!seen || seen->on != *on || !seen->done) && again()) seen = state();
  return std::string("{\"ok\":true,\"keepUnlocked\":{\"enabled\":") + (*on ? "true" : "false") + ",\"serviceTold\":" + (told ? "true" : "false") + ",\"state\":\"" + stateWord(*on, seen) + "\"}}";
}
// The service looks at a new choice within a second.
inline std::function<bool()> waitAMoment() {
  return [until = GetTickCount64() + 4000] { if (GetTickCount64() >= until) return false; Sleep(100); return true; };
}
}
