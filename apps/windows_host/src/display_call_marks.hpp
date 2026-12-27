#pragma once
// display-watch-v1 (display_call_watch.hpp): the display functions of a stream's worker, each with its mark.
#include "display_call_watch.hpp"
#include "display_scale.hpp"
#include "display_v2.hpp"

namespace host {
inline DisplayV2Access watchedDisplayAccess(DisplayV2Access access, DisplayCallWatch& watch) {
  access.query = watch.marked(DisplayCall::query, std::move(access.query));
  if (access.configure) access.configure = [&watch, configure = std::move(access.configure)](const NativeCcdData& ccd, UINT32 flags) {
    return watch.in(flags & SDC_APPLY ? DisplayCall::apply : DisplayCall::validate, [&] { return configure(ccd, flags); });
  };
  access.owned = watch.marked(DisplayCall::outputs, std::move(access.owned));
  access.restoreOwned = watch.marked(DisplayCall::outputs, std::move(access.restoreOwned));
  access.resize = watch.marked(DisplayCall::size, std::move(access.resize));
  access.sizes = watch.marked(DisplayCall::size, std::move(access.sizes));
  access.count = watch.marked(DisplayCall::size, std::move(access.count));
  access.eligible = watch.marked(DisplayCall::desktop, std::move(access.eligible));
  access.store.load = watch.marked(DisplayCall::state, std::move(access.store.load));
  access.store.save = watch.marked(DisplayCall::state, std::move(access.store.save));
  access.store.remove = watch.marked(DisplayCall::state, std::move(access.store.remove));
  access.store.discard = watch.marked(DisplayCall::state, std::move(access.store.discard));
  return access;
}
inline DisplayScaleAccess watchedScaleAccess(DisplayScaleAccess access, DisplayCallWatch& watch) {
  access.find = watch.marked(DisplayCall::scaleRead, std::move(access.find));
  access.read = watch.marked(DisplayCall::scaleRead, std::move(access.read));
  access.write = watch.marked(DisplayCall::scaleWrite, std::move(access.write));
  return access;
}
}  // namespace host
