#pragma once
// A graphics card that hangs or goes away when the test says so, as a real one does when Windows resets it or its
// driver is replaced: D3D11 on a D3D12 device of WARP. Nothing outside this process sees it.
#include "gpu_video.h"
#include <d3d11on12.h>
#include <d3d12.h>

struct LosableCard {
  std::shared_ptr<multitap::gpu::Device> card;
  Microsoft::WRL::ComPtr<ID3D12Device5> device;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
  Microsoft::WRL::ComPtr<ID3D12Fence> gate;

  // False: this Windows has none.
  bool Make() {
    Microsoft::WRL::ComPtr<IDXGIFactory4> factory; Microsoft::WRL::ComPtr<IDXGIAdapter> warp;
    const HMODULE d3d12 = LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32), d3d11 = LoadLibraryExW(L"d3d11.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto create = d3d12 ? reinterpret_cast<PFN_D3D12_CREATE_DEVICE>(reinterpret_cast<void*>(GetProcAddress(d3d12, "D3D12CreateDevice"))) : nullptr;
    const auto over = d3d11 ? reinterpret_cast<PFN_D3D11ON12_CREATE_DEVICE>(reinterpret_cast<void*>(GetProcAddress(d3d11, "D3D11On12CreateDevice"))) : nullptr;
    if (!create || !over || FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))) ||
        FAILED(create(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) return false;
    const D3D12_COMMAND_QUEUE_DESC desc{};
    if (FAILED(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue))) || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)))) return false;
    card = std::make_shared<multitap::gpu::Device>(); card->info.software = true;
    IUnknown* const queues[] = {queue.Get()}; const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    if (FAILED(over(device.Get(), D3D11_CREATE_DEVICE_BGRA_SUPPORT, &level, 1, queues, 1, 0, &card->device, &card->context, nullptr)) || FAILED(card->context.As(&card->multithread))) return false;
    card->multithread->SetMultithreadProtected(TRUE);
    return true;
  }
  // Work that is sent from here on does not begin before GoOn.
  void Hang() { queue->Wait(gate.Get(), 1); }
  void GoOn() { gate->Signal(1); }
  void Lose() { device->RemoveDevice(); }
};
