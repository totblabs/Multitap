// virtual-speaker-v1: Windows' sound outputs (virtual_speaker_native.hpp).
#include "virtual_speaker_native.hpp"
#include <mmdeviceapi.h>
#include <devicetopology.h>
#include <wrl/client.h>

namespace host {
namespace {
// The device that an endpoint is connected to, by its documented way: the endpoint's only connector leads to the filter of the
// device that plays it, whose interface path has the USB vendor and product in it.
std::optional<bool> ownDevice(IMMDevice* device) {
  Com<IDeviceTopology> topology; Com<IConnector> connector;
  if (!device || FAILED(device->Activate(__uuidof(IDeviceTopology), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(topology.GetAddressOf()))) || FAILED(topology->GetConnector(0, &connector))) return std::nullopt;
  LPWSTR path = nullptr;
  if (FAILED(connector->GetDeviceIdConnectedTo(&path)) || !path) return std::nullopt;
  const std::wstring text(path); CoTaskMemFree(path);
  return virtualSpeakerPath(text);
}
}  // namespace

// Its state only, with no right to more: the service is never started or changed here. On a Windows Server it does not run until
// somebody starts it.
uint32_t soundServiceState() {
  const SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (!manager) return 0;
  SERVICE_STATUS state{}; bool known = false;
  if (const SC_HANDLE service = OpenServiceW(manager, L"Audiosrv", SERVICE_QUERY_STATUS)) { known = QueryServiceStatus(service, &state) != FALSE; CloseServiceHandle(service); }
  CloseServiceHandle(manager);
  return known ? state.dwCurrentState : 0;
}

OutputLook soundOutputNow(bool whose) {
  Com<IMMDeviceEnumerator> devices; Com<IMMDevice> device;
  if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices)))) return {};
  const HRESULT found = devices->GetDefaultAudioEndpoint(eRender, eConsole, &device);
  if (FAILED(found) || !device) return {noOutputAnswer(found, soundServiceState()), false};
  if (!whose) return {Output::there, false};
  const auto own = ownDevice(device.Get());
  OutputLook look{!own ? Output::there : *own ? Output::own : Output::other, own && !*own};
  Com<IMMDeviceCollection> active; UINT count = 0;
  if (!look.others && SUCCEEDED(devices->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &active)) && SUCCEEDED(active->GetCount(&count)))
    for (UINT i = 0; i < count && !look.others; ++i) { Com<IMMDevice> one; if (SUCCEEDED(active->Item(i, &one))) { const auto mine = ownDevice(one.Get()); look.others = mine && !*mine; } }
  return look;
}
std::optional<bool> virtualSpeakerEndpoint(const std::wstring& id) {
  Com<IMMDeviceEnumerator> devices; Com<IMMDevice> device;
  if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices))) || FAILED(devices->GetDevice(id.c_str(), &device))) return std::nullopt;
  return ownDevice(device.Get());
}
}  // namespace host
