#include "hooks/resource_capture.h"
#include "core/logger.h"

namespace rdr2mod {

void ResourceCapturePool::Reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    ringIndex_ = 0;
    for (size_t r = 0; r < kRingCount; ++r) {
        for (size_t s = 0; s < kSlotCount; ++s) {
            rings_[r][s].copyTex.Reset();
            rings_[r][s].desc = {};
            rings_[r][s].currentState = D3D12_RESOURCE_STATE_COMMON;
        }
    }
}

size_t ResourceCapturePool::AcquireNextRingSlot() {
    std::lock_guard<std::mutex> lock(mutex_);
    ringIndex_ = (ringIndex_ + 1) % kRingCount;
    return ringIndex_;
}

DXGI_FORMAT ResourceCapturePool::MakeCopyCompatibleFormat(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_D32_FLOAT:               return DXGI_FORMAT_R32_TYPELESS;
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:    return DXGI_FORMAT_R32G8X24_TYPELESS;
        case DXGI_FORMAT_D24_UNORM_S8_UINT:       return DXGI_FORMAT_R24G8_TYPELESS;
        case DXGI_FORMAT_D16_UNORM:               return DXGI_FORMAT_R16_TYPELESS;
        default:                                  return fmt;
    }
}

bool ResourceCapturePool::EnsureSlotAllocated(
    ID3D12Device* device,
    Slot& slot,
    const D3D12_RESOURCE_DESC& srcDesc) {
    const DXGI_FORMAT targetFmt = MakeCopyCompatibleFormat(srcDesc.Format);

    if (slot.copyTex &&
        slot.desc.Width == srcDesc.Width &&
        slot.desc.Height == srcDesc.Height &&
        slot.desc.Format == targetFmt &&
        slot.desc.MipLevels == srcDesc.MipLevels) {
        return true;
    }

    slot.copyTex.Reset();

    D3D12_RESOURCE_DESC copyDesc{};
    copyDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    copyDesc.Alignment = 0;
    copyDesc.Width = srcDesc.Width;
    copyDesc.Height = srcDesc.Height;
    copyDesc.DepthOrArraySize = 1;
    copyDesc.MipLevels = srcDesc.MipLevels > 0 ? srcDesc.MipLevels : 1;
    copyDesc.Format = targetFmt;
    copyDesc.SampleDesc.Count = 1;
    copyDesc.SampleDesc.Quality = 0;
    copyDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    copyDesc.Flags = D3D12_RESOURCE_FLAG_NONE;

    D3D12_HEAP_PROPERTIES heapProps{};
    heapProps.Type = D3D12_HEAP_TYPE_DEFAULT;
    heapProps.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    heapProps.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    heapProps.CreationNodeMask = 1;
    heapProps.VisibleNodeMask = 1;

    const HRESULT hr = device->CreateCommittedResource(
        &heapProps,
        D3D12_HEAP_FLAG_NONE,
        &copyDesc,
        D3D12_RESOURCE_STATE_COPY_DEST,
        nullptr,
        IID_PPV_ARGS(&slot.copyTex));

    if (FAILED(hr)) {
        LOG_ERROR("Failed to allocate ring capture texture (%llux%u, fmt=%d): hr=0x%08X",
                  copyDesc.Width, copyDesc.Height, static_cast<int>(copyDesc.Format), static_cast<unsigned>(hr));
        return false;
    }

    slot.desc = copyDesc;
    slot.currentState = D3D12_RESOURCE_STATE_COPY_DEST;
    return true;
}

ResourceCapturePool::CapturedTexture ResourceCapturePool::CopyTextureOnCommandList(
    ID3D12Device* device,
    ID3D12GraphicsCommandList* cmdList,
    ID3D12Resource* source,
    D3D12_RESOURCE_STATES assumedSourceState,
    size_t ringSlot,
    size_t slotIndex) {
    CapturedTexture result{};
    if (!device || !cmdList || !source || ringSlot >= kRingCount || slotIndex >= kSlotCount) {
        return result;
    }

    const D3D12_RESOURCE_DESC srcDesc = source->GetDesc();
    if (srcDesc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || srcDesc.SampleDesc.Count != 1) {
        return result;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    Slot& slot = rings_[ringSlot][slotIndex];
    if (!EnsureSlotAllocated(device, slot, srcDesc)) {
        return result;
    }

    const bool isMultiPlaneDepthStencil =
        (slot.desc.Format == DXGI_FORMAT_R32G8X24_TYPELESS) ||
        (slot.desc.Format == DXGI_FORMAT_R24G8_TYPELESS);
    const UINT subresource = isMultiPlaneDepthStencil ? 0u : D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;

    D3D12_RESOURCE_BARRIER preBarriers[2]{};
    UINT preCount = 0;

    if (assumedSourceState != D3D12_RESOURCE_STATE_COPY_SOURCE) {
        preBarriers[preCount].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        preBarriers[preCount].Transition.pResource = source;
        preBarriers[preCount].Transition.Subresource = subresource;
        preBarriers[preCount].Transition.StateBefore = assumedSourceState;
        preBarriers[preCount].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        ++preCount;
    }

    if (slot.currentState != D3D12_RESOURCE_STATE_COPY_DEST) {
        preBarriers[preCount].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        preBarriers[preCount].Transition.pResource = slot.copyTex.Get();
        preBarriers[preCount].Transition.Subresource = subresource;
        preBarriers[preCount].Transition.StateBefore = slot.currentState;
        preBarriers[preCount].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
        ++preCount;
    }

    if (preCount > 0) {
        cmdList->ResourceBarrier(preCount, preBarriers);
    }

    if (isMultiPlaneDepthStencil) {
        // Copy Plane 0 (Depth) only so RDR2's Plane 1 (Stencil) state is never touched
        D3D12_TEXTURE_COPY_LOCATION dstLoc{};
        dstLoc.pResource = slot.copyTex.Get();
        dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dstLoc.SubresourceIndex = 0;

        D3D12_TEXTURE_COPY_LOCATION srcLoc{};
        srcLoc.pResource = source;
        srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        srcLoc.SubresourceIndex = 0;

        cmdList->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
    } else {
        cmdList->CopyResource(slot.copyTex.Get(), source);
    }

    D3D12_RESOURCE_BARRIER postBarriers[2]{};
    UINT postCount = 0;

    if (assumedSourceState != D3D12_RESOURCE_STATE_COPY_SOURCE) {
        postBarriers[postCount].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        postBarriers[postCount].Transition.pResource = source;
        postBarriers[postCount].Transition.Subresource = subresource;
        postBarriers[postCount].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
        postBarriers[postCount].Transition.StateAfter = assumedSourceState;
        ++postCount;
    }

    postBarriers[postCount].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    postBarriers[postCount].Transition.pResource = slot.copyTex.Get();
    postBarriers[postCount].Transition.Subresource = subresource;
    postBarriers[postCount].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    postBarriers[postCount].Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    ++postCount;

    cmdList->ResourceBarrier(postCount, postBarriers);
    slot.currentState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

    result.resource = slot.copyTex.Get();
    result.state = slot.currentState;
    result.width = static_cast<uint32_t>(srcDesc.Width);
    result.height = srcDesc.Height;
    result.format = slot.desc.Format;
    return result;
}

} // namespace rdr2mod
