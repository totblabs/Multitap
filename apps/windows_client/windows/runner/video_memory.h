#pragma once
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
namespace multitap {
inline uint64_t AvailableVideoSystemMemory(){
  MEMORYSTATUSEX state{};state.dwLength=sizeof(state);
  if(!GlobalMemoryStatusEx(&state))return 0;
  return std::min<uint64_t>(state.ullAvailPhys,state.ullAvailPageFile);
}
// Tests only (client_engine_failure_test.cpp): an allocation above this many bytes is refused,
// the way it is when the PC is short of memory. 0: no cap.
inline std::atomic<uint64_t> test_video_allocation_cap{0};
inline bool VideoAllocationFits(uint64_t bytes){
  if(const uint64_t cap=test_video_allocation_cap.load(std::memory_order_relaxed);cap&&bytes>cap)return false;
  const auto available=AvailableVideoSystemMemory();return available&&bytes<=available;
}
}
