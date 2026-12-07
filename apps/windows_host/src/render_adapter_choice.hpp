#pragma once
// Which GPU the Host asks its virtual display to render on: one rule for its two
// users. The display service sends it to the driver (native_render_adapter.hpp).
// The session worker creates its warm capture device on it (media_warmup.hpp):
// a capture's device is handed on only when it sits on the adapter Windows lists
// first once the virtual display is the desktop, and that is the adapter the
// display renders on.
#include "gpu_h264.hpp"
#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <span>

namespace host {
// Inventory is not an open-device proof. The probe must return the SAME LUID.
inline std::optional<uint64_t> chooseNativeRenderAdapter(std::span<const gpu::Adapter> adapters,
    const std::function<std::optional<uint64_t>(const gpu::Adapter&)>& probe){
  if(adapters.size()>256||!probe)return {};
  std::set<uint64_t> seen;for(const auto& adapter:adapters)if(gpu::vendorFromId(adapter.vendorId)!=gpu::Vendor::unknown&&(!adapter.luid||!seen.insert(adapter.luid).second))return {};
  size_t tried=0;for(const auto& adapter:adapters){
    // Basic Render Driver can lack DXGI's SOFTWARE flag on a virtual machine.
    if(gpu::vendorFromId(adapter.vendorId)==gpu::Vendor::unknown)continue;
    if(tried++==3)break;
    try{const auto opened=probe(adapter);if(opened&&*opened==adapter.luid)return opened;}catch(...){ }
  }
  return {};
}
}  // namespace host
