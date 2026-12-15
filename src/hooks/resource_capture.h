#pragma once

#include <d3d12.h>
#include <wrl/client.h>
#include <cstdint>
#include <mutex>

namespace rdr2mod {

// Safely snapshots transient RDR2 render targets (Depth, Motion Vectors, HUD-less DLSS Output)
// into dedicated D3D12 textures on the game's command list right after NGX EvaluateFeature.
// This guarantees Streamline reads intact buffers during SwapChain::Present even if RAGE
// reuses or transitions the original transient heap resources before Present.
class ResourceCapturePool {
public:
    struct CapturedTexture {
        ID3D12Resource* resource = nullptr;
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
        uint32_t width = 0;
        uint32_t height = 0;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    };

    void Reset();

    CapturedTexture CopyTextureOnCommandList(
        ID3D12Device* device,
        ID3D12GraphicsCommandList* cmdList,
        ID3D12Resource* source,
        D3D12_RESOURCE_STATES assumedSourceState,
        size_t slotIndex);

    static constexpr size_t kSlotDepth        = 0;
    static constexpr size_t kSlotMotionVector = 1;
    static constexpr size_t kSlotHudlessColor = 2;
    static constexpr size_t kSlotCount        = 3;

private:
    struct Slot {
        Microsoft::WRL::ComPtr<ID3D12Resource> copyTex;
        D3D12_RESOURCE_DESC desc{};
        D3D12_RESOURCE_STATES currentState = D3D12_RESOURCE_STATE_COMMON;
    };

    static DXGI_FORMAT MakeCopyCompatibleFormat(DXGI_FORMAT fmt);
    bool EnsureSlotAllocated(ID3D12Device* device, Slot& slot, const D3D12_RESOURCE_DESC& srcDesc);

    std::mutex mutex_;
    Slot slots_[kSlotCount]{};
};

} // namespace rdr2mod
