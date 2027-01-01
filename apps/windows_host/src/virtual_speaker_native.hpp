#pragma once
// virtual-speaker-v1 on Windows (virtual_speaker.hpp has the rules): what its sound plays into now. Read only: no device of the
// machine is changed or chosen. It runs in the session worker, as the signed-in user, whose default output it is.
#include "virtual_speaker.hpp"

namespace host {
// Windows' answer now. `whose`: also whether the default output is the Host's speaker, and whether another device is there. The
// calling thread has COM.
OutputLook soundOutputNow(bool whose);
// What Windows' sound service does (SERVICE_RUNNING...), 0 where that could not be asked.
uint32_t soundServiceState();
// What it means that Windows gave no default output (`answer`, its HRESULT). Only the running service knows of its devices: one that
// is stopped gives the same answer as a PC without any, and so may one that only starts.
inline Output noOutputAnswer(HRESULT answer, uint32_t service) {
  if (service == SERVICE_STOPPED) return Output::stopped;
  return service == SERVICE_RUNNING && answer == HRESULT_FROM_WIN32(ERROR_NOT_FOUND) ? Output::none : Output::unknown;
}
// Whether the endpoint with this id is the Host's speaker; nothing: it is not there, or Windows did not say what it is.
std::optional<bool> virtualSpeakerEndpoint(const std::wstring& id);
}  // namespace host
