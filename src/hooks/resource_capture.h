#pragma once

#include <d3d12.h>
#include <wrl/client.h>
#include <cstdint>
#include <mutex>

namespace rdr2mod {

// 16-frame ring-buffered GPU capture pool for RDR2's transient Depth, Motion Vectors, and
// HUD-less DLSS Output textures. Ring-buffering prevents Frame N+1 from overwriting Frame N's
// textures while Streamline's asynchronous DLSS-G / 6x MFG queue is still reading them on the GPU.
class ResourceCapturePool {
public:
    struct CapturedTexture {
        ID3D12Resource* resource = nullptr;
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
        uint32_t width = 0;
        uint32_t height = 0;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    };

    static constexpr size_t kRingCount        = 16;
    static constexpr size_t kSlotDepth        = 0;
    static constexpr size_t kSlotMotionVector = 1;
    static constexpr size_t kSlotHudlessColor = 2;
    static constexpr size_t kSlotCount        = 3;

    void Reset();
    size_t AcquireNextRingSlot();

    CapturedTexture CopyTextureOnCommandList(
        ID3D12Device* device,
        ID3D12GraphicsCommandList* cmdList,
        ID3D12Resource* source,
        D3D12_RESOURCE_STATES assumedSourceState,
        size_t ringSlot,
        size_t slotIndex);

private:
    struct Slot {
        Microsoft::WRL::ComPtr<ID3D12Resource> copyTex;
        D3D12_RESOURCE_DESC desc{};
        D3D12_RESOURCE_STATES currentState = D3D12_RESOURCE_STATE_COMMON;
    };

    static DXGI_FORMAT MakeCopyCompatibleFormat(DXGI_FORMAT fmt);
    bool EnsureSlotAllocated(ID3D12Device* device, Slot& slot, const D3D12_RESOURCE_DESC& srcDesc);

    std::mutex mutex_;
    size_t ringIndex_ = 0;
    Slot rings_[kRingCount][kSlotCount]{};
};

} // namespace rdr2mod
