// SPDX-License-Identifier: GPL-3.0-or-later
// Standalone D3D12 presentation control for an interactive Windows desktop.
#include <cstdio>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <stdexcept>
#include <utility>
#include <windows.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;

static void check(HRESULT hr, const char *step) {
  if (FAILED(hr)) {
    std::fprintf(stderr, "%s: 0x%08lx\n", step, static_cast<unsigned long>(hr));
    throw std::runtime_error(step);
  }
}
static void pump() {
  MSG msg{};
  while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
}
int main() try {
  ComPtr<IDXGIFactory4> factory;
  check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "DXGI factory");
  ComPtr<IDXGIAdapter1> adapter;
  ComPtr<ID3D12Device> device;
  DXGI_ADAPTER_DESC1 adapter_desc{};
  for (UINT i = 0;; ++i) {
    const HRESULT result =
        factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf());
    if (result == DXGI_ERROR_NOT_FOUND)
      break;
    check(result, "adapter enumeration");
    check(adapter->GetDesc1(&adapter_desc), "adapter description");
    if (!(adapter_desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
        SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0,
                                    IID_PPV_ARGS(&device))))
      break;
  }
  if (!device)
    throw std::runtime_error("hardware D3D12 adapter unavailable");
  HWND hwnd = CreateWindowExW(0, L"STATIC", L"NexusVI D3D12 restore test",
                              WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                              480, 320, nullptr, nullptr,
                              GetModuleHandleW(nullptr), nullptr);
  if (!hwnd)
    throw std::runtime_error("window creation");
  ShowWindow(hwnd, SW_SHOW);
  D3D12_COMMAND_QUEUE_DESC qd{};
  ComPtr<ID3D12CommandQueue> queue;
  check(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)), "direct queue");
  DXGI_SWAP_CHAIN_DESC1 desc{};
  desc.Width = 320;
  desc.Height = 240;
  desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  desc.BufferCount = 2;
  desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  ComPtr<IDXGISwapChain1> swap1;
  check(factory->CreateSwapChainForHwnd(queue.Get(), hwnd, &desc, nullptr,
                                        nullptr, &swap1),
        "swap chain");
  ComPtr<IDXGISwapChain3> swap;
  check(swap1.As(&swap), "swap chain interface");
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  check(device->CreateCommandAllocator(qd.Type, IID_PPV_ARGS(&allocator)),
        "allocator");
  check(device->CreateCommandList(0, qd.Type, allocator.Get(), nullptr,
                                  IID_PPV_ARGS(&list)),
        "command list");
  check(list->Close(), "initial list close");
  D3D12_DESCRIPTOR_HEAP_DESC hd{};
  hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
  hd.NumDescriptors = desc.BufferCount;
  ComPtr<ID3D12DescriptorHeap> heap;
  check(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)), "RTV heap");
  ComPtr<ID3D12Resource> buffers[2];
  D3D12_CPU_DESCRIPTOR_HANDLE handles[2];
  for (UINT i = 0; i < desc.BufferCount; ++i) {
    check(swap->GetBuffer(i, IID_PPV_ARGS(&buffers[i])), "back buffer");
    handles[i] = heap->GetCPUDescriptorHandleForHeapStart();
    handles[i].ptr += i * device->GetDescriptorHandleIncrementSize(hd.Type);
    device->CreateRenderTargetView(buffers[i].Get(), nullptr, handles[i]);
  }
  ComPtr<ID3D12Fence> fence;
  check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)),
        "fence");
  HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (!done)
    throw std::runtime_error("fence event");
  unsigned frames = 0, cycles = 0;
  for (unsigned batch = 0; batch < 4; ++batch) {
    if (batch) {
      ShowWindow(hwnd, SW_MINIMIZE);
      pump();
      if (!IsIconic(hwnd))
        throw std::runtime_error("minimize not observed");
      Sleep(250);
      ShowWindow(hwnd, SW_RESTORE);
      pump();
      if (IsIconic(hwnd))
        throw std::runtime_error("restore not observed");
      ++cycles;
    }
    for (unsigned n = 0; n < 30; ++n) {
      pump();
      UINT i = swap->GetCurrentBackBufferIndex();
      check(allocator->Reset(), "allocator reset");
      check(list->Reset(allocator.Get(), nullptr), "list reset");
      D3D12_RESOURCE_BARRIER b{};
      b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      b.Transition = {buffers[i].Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                      D3D12_RESOURCE_STATE_PRESENT,
                      D3D12_RESOURCE_STATE_RENDER_TARGET};
      list->ResourceBarrier(1, &b);
      const float color[] = {0.1f, 0.15f + 0.1f * batch, 0.25f, 1.0f};
      list->ClearRenderTargetView(handles[i], color, 0, nullptr);
      std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
      list->ResourceBarrier(1, &b);
      check(list->Close(), "close");
      ID3D12CommandList *submit[] = {list.Get()};
      queue->ExecuteCommandLists(1, submit);
      const HRESULT shown = swap->Present(1, 0);
      check(shown, "present");
      if (shown != S_OK)
        throw std::runtime_error("present did not return S_OK");
      check(queue->Signal(fence.Get(), ++frames), "signal");
      check(fence->SetEventOnCompletion(frames, done),
            "fence event registration");
      if (WaitForSingleObject(done, 3000) != WAIT_OBJECT_0)
        throw std::runtime_error("GPU wait failed");
    }
  }
  check(device->GetDeviceRemovedReason(), "device health");
  CloseHandle(done);
  DestroyWindow(hwnd);
  std::printf("{\"vendor_id\":%u,\"device_id\":%u,\"presented_frames\":%u,"
              "\"restores\":%u,\"frames_after_each_restore\":30}\n",
              adapter_desc.VendorId, adapter_desc.DeviceId, frames, cycles);
  return 0;
} catch (const std::exception &e) {
  std::fprintf(stderr, "%s\n", e.what());
  return 1;
}
