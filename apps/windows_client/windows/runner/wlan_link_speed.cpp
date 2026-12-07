// The link speed Windows reports for a network adapter, for wlan_streaming.h.
// A file of its own: the IP helper's headers need Winsock 2's, which must come
// before <windows.h>.
#include <winsock2.h>
#include <ws2ipdef.h>
#include <iphlpapi.h>

#include <cstdint>

namespace multitap {
DWORD WlanAdapterLinkSpeed(const GUID* adapter, uint64_t* receiveBps, uint64_t* transmitBps) noexcept {
  NET_LUID luid{};
  const DWORD found = ConvertInterfaceGuidToLuid(adapter, &luid);
  if (found != NO_ERROR) return found;
  MIB_IF_ROW2 row{};
  row.InterfaceLuid = luid;
  const DWORD read = GetIfEntry2(&row);
  if (read != NO_ERROR) return read;
  *receiveBps = row.ReceiveLinkSpeed;
  *transmitBps = row.TransmitLinkSpeed;
  return NO_ERROR;
}
}
