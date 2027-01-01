#pragma once
#include <windows.h>
#include <atomic>
namespace amf { class AMFFactory; }
namespace host::gpu {
// amf-runtime-kept-v1: a library of Windows' own folder, loaded for the rest of the process, whoever lets it go (null and
// Windows' error where it does not load; asked again by the next one). An encoder's Direct3D device outlives it: the next
// picture size gets the same device (media_warmup.hpp CaptureDevices). AMD lets its runtime go only after the device, and
// OBS never does.
HMODULE keptLibrary(const wchar_t* name, DWORD& error) noexcept;
}
// Test-only switch for the AMD backend (gpu_h264_amf_test.cpp). The product never sets it. No environment, settings or
// wire setter.
namespace host::gpu::amftesting {
// Non-null: the encoder opens this factory on the D3D11 device it is given (or on WARP), in place of the installed
// amfrt64.dll on an AMD adapter, so that what it does with each answer of a driver can be met without an AMD card.
extern std::atomic<::amf::AMFFactory*> factory;
// As in a process that has asked no card yet (gpu_h264_amf_policy.hpp CardMemory).
void forget();
}
