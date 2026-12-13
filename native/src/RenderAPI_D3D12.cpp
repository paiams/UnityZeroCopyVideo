#include "RenderAPI.h"
#include "PlatformBase.h"
#include "UzcvInternal.h"

#if SUPPORT_D3D12

#include <dxgi1_6.h>
#include <d3d12.h>
#include <wrl/client.h>
#include "d3dx12.h"
#include "Unity/IUnityGraphicsD3D12.h"

#include <algorithm>
#include <cassert>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>

using Microsoft::WRL::ComPtr;

class RenderAPI_D3D12 : public RenderAPI
{
public:
    ~RenderAPI_D3D12() override { release_resources(); }

    void ProcessDeviceEvent(UnityGfxDeviceEventType type, IUnityInterfaces* interfaces) override;
    bool GetUsesReverseZ() override { return true; }
    void* GetSharedD3D12Device() override;
    void RetireStreamUpload(int index) override;
    bool UploadNV12TextureForStream(int index, void* yHandle, void* uvHandle, int width, int height, const uint8_t* yData, int yStride, const uint8_t* uvData, int uvStride) override;
    CopyResult CopyD3D12NV12TextureForStream(int index, void* srcTexture, void* srcUVTexture, int srcArraySlice, void* srcSyncFence,
        uint64_t srcSyncFenceValue, std::shared_ptr<void> frameOwner, void* dstYTexture, void* dstUVTexture,
        int width, int height) override;
    bool IsStreamUploadPending(int index) override;
    void ReleaseCompletedUploads(bool retirePending) override;
    void* BeginModifyTexture(void* textureHandle, int textureWidth, int textureHeight, int* outRowPitch) override;
    void EndModifyTexture(void* textureHandle, int textureWidth, int textureHeight, int rowPitch, void* dataPtr) override;
    void AbortModifyTextureForStream(int index, void*, void*) override;
    void* BeginModifyTextureForStream(int index, void* textureHandle, int textureWidth, int textureHeight, int* outRowPitch) override;
    bool EndModifyTextureForStream(int index, void* textureHandle, int textureWidth, int textureHeight, int rowPitch, void* dataPtr) override;

private:
    struct StreamUploadSlot
    {
        ComPtr<ID3D12Resource> uploadBuffer;
        ComPtr<ID3D12CommandAllocator> cmdAllocator;
        ComPtr<ID3D12GraphicsCommandList> cmdList;
        UINT64 fenceValue = 0;
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        bool isMapped = false;
        std::shared_ptr<void> inFlightFrameOwner;
        ComPtr<ID3D12Resource> inFlightTargets[2];
    };

    bool get_upload_resource(ComPtr<ID3D12Resource>& resource, UINT64 size);
    ID3D12Device* get_upload_device_locked();
    StreamUploadSlot* get_or_create_upload_locked(int index, ID3D12Device* device);
    bool create_command_list_locked(StreamUploadSlot& slot, ID3D12Device* device);
    bool reset_commands_locked(StreamUploadSlot& slot, ID3D12Device* device);
    void release_resources();
    void retire_uploads();
    UINT64 sweep_uploads_locked();
    bool retire_upload_locked(StreamUploadSlot& slot);
    void abort_modify_locked(StreamUploadSlot& slot);

    IUnityGraphicsD3D12v7* s_d3d12 = nullptr;
    using Uploads = std::array<std::unique_ptr<StreamUploadSlot>, kD3D12UploadSlots>;
    std::unordered_map<int, Uploads> m_textureUploads;
    std::vector<std::unique_ptr<StreamUploadSlot>> m_retiringUploads;
    ComPtr<ID3D12Fence> m_uploadFence;
    std::mutex m_uploadMutex;
    std::condition_variable m_uploadChanged;
    std::thread m_uploadRetirement;
    bool m_retirePending = false;
    bool m_stopUploadRetirement = false;
};

RenderAPI* CreateRenderAPI_D3D12()
{
    return new RenderAPI_D3D12();
}

void RenderAPI_D3D12::ProcessDeviceEvent(UnityGfxDeviceEventType type, IUnityInterfaces* interfaces)
{
    if (type == kUnityGfxDeviceEventInitialize)
    {
        std::lock_guard<std::mutex> lock(m_uploadMutex);
        s_d3d12 = interfaces->Get<IUnityGraphicsD3D12v7>();
        m_stopUploadRetirement = false;
        auto* device = get_upload_device_locked();
        if (device)
        {
            const UnityD3D12PluginEventConfig config{
                kUnityD3D12GraphicsQueueAccess_DontCare,
                kUnityD3D12EventConfigFlag_SyncWorkerThreads |
                    kUnityD3D12EventConfigFlag_ModifiesCommandBuffersState |
                    kUnityD3D12EventConfigFlag_EnsurePreviousFrameSubmission,
                false
            };
            s_d3d12->ConfigureEvent(UZCV_RENDER_EVENT_UPDATE, &config);
        }
        SetSharedD3D12Device(device);
    }
    else if (type == kUnityGfxDeviceEventShutdown)
    {
        release_resources();
    }
}

void* RenderAPI_D3D12::GetSharedD3D12Device()
{
    std::lock_guard<std::mutex> lock(m_uploadMutex);
    return get_upload_device_locked();
}

ID3D12Device* RenderAPI_D3D12::get_upload_device_locked()
{
    return s_d3d12 && !m_stopUploadRetirement ? s_d3d12->GetDevice() : nullptr;
}

void RenderAPI_D3D12::release_resources()
{
    {
        std::lock_guard<std::mutex> lock(m_uploadMutex);
        if (!s_d3d12) return;
        SetSharedD3D12Device(nullptr);
        m_stopUploadRetirement = true;
        for (auto& entry : m_textureUploads)
            for (auto& slot : entry.second)
                if (slot) abort_modify_locked(*slot);
    }
    m_uploadChanged.notify_one();
    if (m_uploadRetirement.joinable()) m_uploadRetirement.join();

    std::lock_guard<std::mutex> lock(m_uploadMutex);
    assert(m_retiringUploads.empty());
    m_textureUploads.clear();
    m_retiringUploads.clear();
    m_uploadFence.Reset();
    m_retirePending = false;
    s_d3d12 = nullptr;
}

bool RenderAPI_D3D12::get_upload_resource(ComPtr<ID3D12Resource>& resource, UINT64 size)
{
    if (resource && resource->GetDesc().Width >= size) return true;
    const CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_UPLOAD);
    const auto desc = CD3DX12_RESOURCE_DESC::Buffer(size);
    ComPtr<ID3D12Resource> replacement;
    if (FAILED(s_d3d12->GetDevice()->CreateCommittedResource(
            &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ,
            nullptr, IID_PPV_ARGS(&replacement))))
        return false;
    replacement->SetName(L"UnityZeroCopyVideo texture upload");
    resource = std::move(replacement);
    return true;
}

static bool is_device_resource(ID3D12Resource* resource, ID3D12Device* device)
{
    ComPtr<ID3D12Device> owner;
    return SUCCEEDED(resource->GetDevice(IID_PPV_ARGS(&owner))) && owner.Get() == device;
}

static DXGI_FORMAT typeless_fmt_to_typed(DXGI_FORMAT format)
{
    switch (format)
    {
        case DXGI_FORMAT_R8_TYPELESS: return DXGI_FORMAT_R8_UNORM;
        case DXGI_FORMAT_R8G8_TYPELESS: return DXGI_FORMAT_R8G8_UNORM;
        default: return format;
    }
}

RenderAPI_D3D12::StreamUploadSlot* RenderAPI_D3D12::get_or_create_upload_locked(int index, ID3D12Device* device)
{
    if (!m_uploadFence)
    {
        m_uploadFence = s_d3d12->GetFrameFence();
        if (!m_uploadFence) return nullptr;
        try
        {
            m_uploadRetirement = std::thread(&RenderAPI_D3D12::retire_uploads, this);
        }
        catch (const std::system_error&)
        {
            m_uploadFence.Reset();
            return nullptr;
        }
    }

    // The front slot also identifies the mapping between Begin and EndModifyTexture.
    auto& uploads = m_textureUploads[index];
    for (auto& slot : uploads)
    {
        if (!slot)
        {
            auto next = std::make_unique<StreamUploadSlot>();
            if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&next->cmdAllocator))) ||
                !create_command_list_locked(*next, device))
                return nullptr;
            slot = std::move(next);
        }
        if (slot->isMapped || retire_upload_locked(*slot))
        {
            if (&slot != &uploads.front()) slot.swap(uploads.front());
            break;
        }
    }
    return uploads.front().get();
}

bool RenderAPI_D3D12::create_command_list_locked(StreamUploadSlot& slot, ID3D12Device* device)
{
    ComPtr<ID3D12GraphicsCommandList> list;
    if (FAILED(device->CreateCommandList(
            0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.cmdAllocator.Get(), nullptr, IID_PPV_ARGS(&list))) ||
        FAILED(list->Close()))
        return false;
    slot.cmdList = std::move(list);
    return true;
}

bool RenderAPI_D3D12::reset_commands_locked(StreamUploadSlot& slot, ID3D12Device* device)
{
    if (!slot.cmdList && !create_command_list_locked(slot, device)) return false;
    if (FAILED(slot.cmdAllocator->Reset())) return false;
    if (FAILED(slot.cmdList->Reset(slot.cmdAllocator.Get(), nullptr)))
    {
        slot.cmdList.Reset();
        return false;
    }
    return true;
}

bool RenderAPI_D3D12::retire_upload_locked(StreamUploadSlot& slot)
{
    // GetCompletedValue returns UINT64_MAX after device removal.
    if (slot.fenceValue && (!m_uploadFence || m_uploadFence->GetCompletedValue() < slot.fenceValue)) return false;
    slot.fenceValue = 0;
    slot.inFlightFrameOwner.reset();
    for (auto& target : slot.inFlightTargets) target.Reset();
    return true;
}

bool RenderAPI_D3D12::IsStreamUploadPending(int index)
{
    std::lock_guard<std::mutex> lock(m_uploadMutex);
    const auto it = m_textureUploads.find(index);
    // A blocked Unity queue must not retain another set of GPU resources on every restart.
    // Existing streams can finish using their bounded slots while new handles wait for the fence.
    if (it == m_textureUploads.end()) return m_retiringUploads.size() >= 32;
    for (auto& slot : it->second)
        if (!slot || retire_upload_locked(*slot)) return false;
    return true;
}

void RenderAPI_D3D12::RetireStreamUpload(int index)
{
    std::lock_guard<std::mutex> lock(m_uploadMutex);
    const auto it = m_textureUploads.find(index);
    if (it == m_textureUploads.end()) return;

    for (auto& slot : it->second)
    {
        if (!slot) continue;
        abort_modify_locked(*slot);
        if (!retire_upload_locked(*slot))
        {
            m_retiringUploads.push_back(std::move(slot));
            m_retirePending = true;
            m_uploadChanged.notify_one();
        }
    }
    m_textureUploads.erase(it);
}

UINT64 RenderAPI_D3D12::sweep_uploads_locked()
{
    UINT64 pending = 0;
    const auto sweep = [&](StreamUploadSlot& slot)
    {
        if (retire_upload_locked(slot)) return true;
        if (!pending || slot.fenceValue < pending) pending = slot.fenceValue;
        return false;
    };
    for (auto& entry : m_textureUploads)
        for (auto& slot : entry.second)
            if (slot) sweep(*slot);
    m_retiringUploads.erase(
        std::remove_if(m_retiringUploads.begin(), m_retiringUploads.end(),
            [&](const auto& slot) { return sweep(*slot); }),
        m_retiringUploads.end());
    return pending;
}

void RenderAPI_D3D12::ReleaseCompletedUploads(bool retirePending)
{
    std::lock_guard<std::mutex> lock(m_uploadMutex);
    if (sweep_uploads_locked() && retirePending)
    {
        m_retirePending = true;
        m_uploadChanged.notify_one();
    }
}

void RenderAPI_D3D12::retire_uploads()
{
    std::unique_lock<std::mutex> lock(m_uploadMutex);
    for (;;)
    {
        m_uploadChanged.wait(lock, [this] { return m_retirePending || m_stopUploadRetirement; });
        const UINT64 pending = sweep_uploads_locked();
        if (!pending)
        {
            if (m_stopUploadRetirement) return;
            m_retirePending = false;
            continue;
        }

        // A null event waits in this thread. The cached fence is released after join.
        auto* fence = m_uploadFence.Get();
        lock.unlock();
        if (FAILED(fence->SetEventOnCompletion(pending, nullptr))) Sleep(1);
        lock.lock();
    }
}

RenderAPI::CopyResult RenderAPI_D3D12::CopyD3D12NV12TextureForStream(int index, void* srcTexture, void* srcUVTexture, int srcArraySlice,
    void* srcSyncFence, uint64_t srcSyncFenceValue, std::shared_ptr<void> frameOwner,
    void* dstYTexture, void* dstUVTexture, int width, int height)
{
    if (index < 0 || !srcTexture || !srcSyncFence || !frameOwner ||
        !dstYTexture || !dstUVTexture || width <= 0 || height <= 0 || srcArraySlice < 0)
        return CopyResult::Failed;

    std::lock_guard<std::mutex> lock(m_uploadMutex);
    auto* device = get_upload_device_locked();
    if (!device) return CopyResult::Failed;
    const bool separatePlanes = srcUVTexture != nullptr;
    auto* srcY = static_cast<ID3D12Resource*>(srcTexture);
    auto* srcUV = separatePlanes ? static_cast<ID3D12Resource*>(srcUVTexture) : srcY;
    auto* dstY = static_cast<ID3D12Resource*>(dstYTexture);
    auto* dstUV = static_cast<ID3D12Resource*>(dstUVTexture);
    for (auto* resource : {srcY, srcUV, dstY, dstUV})
        if (!is_device_resource(resource, device)) return CopyResult::Failed;

    const auto srcDesc = srcY->GetDesc();
    const auto yDesc = dstY->GetDesc();
    const auto uvDesc = dstUV->GetDesc();
    const UINT uvW = UINT(width / 2 + width % 2);
    const UINT uvH = UINT(height / 2 + height % 2);
    if (srcDesc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
        srcDesc.Format != (separatePlanes ? DXGI_FORMAT_R8_UNORM : DXGI_FORMAT_NV12) ||
        srcDesc.SampleDesc.Count != 1 || srcDesc.Width < UINT64(width) || srcDesc.Height < UINT(height) ||
        UINT(srcArraySlice) >= srcDesc.DepthOrArraySize ||
        yDesc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || yDesc.SampleDesc.Count != 1 ||
        yDesc.Width != UINT64(width) || yDesc.Height != UINT(height) ||
        typeless_fmt_to_typed(yDesc.Format) != DXGI_FORMAT_R8_UNORM ||
        uvDesc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || uvDesc.SampleDesc.Count != 1 ||
        uvDesc.Width != UINT64(uvW) || uvDesc.Height != uvH ||
        typeless_fmt_to_typed(uvDesc.Format) != DXGI_FORMAT_R8G8_UNORM)
        return CopyResult::Failed;
    if (separatePlanes)
    {
        const auto srcUvDesc = srcUV->GetDesc();
        if (srcUvDesc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
            srcUvDesc.Format != DXGI_FORMAT_R8G8_UNORM || srcUvDesc.SampleDesc.Count != 1 ||
            srcUvDesc.Width < uvW || srcUvDesc.Height < uvH)
            return CopyResult::Failed;
    }

    auto* upload = get_or_create_upload_locked(index, device);
    if (!upload) return CopyResult::Failed;
    auto& slot = *upload;
    if (slot.isMapped || !retire_upload_locked(slot)) return CopyResult::Pending;
    if (m_uploadFence->GetCompletedValue() == UINT64_MAX) return CopyResult::Failed;
    const auto decoded = static_cast<ID3D12Fence*>(srcSyncFence)->GetCompletedValue();
    if (decoded == UINT64_MAX) return CopyResult::Failed;
    if (decoded < srcSyncFenceValue) return CopyResult::Pending;

    const UINT ySrcSub = D3D12CalcSubresource(0, UINT(srcArraySlice), 0, srcDesc.MipLevels, srcDesc.DepthOrArraySize);
    const UINT uvSrcSub = separatePlanes ? 0 :
        D3D12CalcSubresource(0, UINT(srcArraySlice), 1, srcDesc.MipLevels, srcDesc.DepthOrArraySize);
    if (!reset_commands_locked(slot, device)) return CopyResult::Failed;

    constexpr auto common = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_BARRIER barriers[] = {
        CD3DX12_RESOURCE_BARRIER::Transition(srcY, common, D3D12_RESOURCE_STATE_COPY_SOURCE, ySrcSub),
        CD3DX12_RESOURCE_BARRIER::Transition(srcUV, common, D3D12_RESOURCE_STATE_COPY_SOURCE, uvSrcSub),
        CD3DX12_RESOURCE_BARRIER::Transition(dstY, common, D3D12_RESOURCE_STATE_COPY_DEST, 0),
        CD3DX12_RESOURCE_BARRIER::Transition(dstUV, common, D3D12_RESOURCE_STATE_COPY_DEST, 0)
    };
    slot.cmdList->ResourceBarrier(4, barriers);

    const CD3DX12_TEXTURE_COPY_LOCATION ySrc(srcY, ySrcSub), uvSrc(srcUV, uvSrcSub);
    const CD3DX12_TEXTURE_COPY_LOCATION yDest(dstY, 0u), uvDest(dstUV, 0u);
    const D3D12_BOX yBox{0, 0, 0, UINT(width), UINT(height), 1};
    const D3D12_BOX uvBox{0, 0, 0, uvW, uvH, 1};
    slot.cmdList->CopyTextureRegion(&yDest, 0, 0, 0, &ySrc, &yBox);
    slot.cmdList->CopyTextureRegion(&uvDest, 0, 0, 0, &uvSrc, &uvBox);

    for (auto& barrier : barriers)
        std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    slot.cmdList->ResourceBarrier(4, barriers);
    if (FAILED(slot.cmdList->Close()))
    {
        slot.cmdList.Reset();
        return CopyResult::Failed;
    }

    UnityGraphicsD3D12ResourceState states[] = {{dstY, common, common}, {dstUV, common, common}};
    slot.inFlightTargets[0] = dstY;
    slot.inFlightTargets[1] = dstUV;
    slot.inFlightFrameOwner = std::move(frameOwner);
    slot.fenceValue = s_d3d12->ExecuteCommandList(slot.cmdList.Get(), 2, states);
    return CopyResult::Submitted;
}

bool RenderAPI_D3D12::UploadNV12TextureForStream(int index, void* yHandle, void* uvHandle, int width, int height, const uint8_t* yData, int yStride, const uint8_t* uvData, int uvStride)
{
    if (index < 0 || !yHandle || !uvHandle || !yData || !uvData || width <= 0 || height <= 0)
        return false;
    const int uvW = width / 2 + width % 2;
    const int uvH = height / 2 + height % 2;
    if (yStride < width || uvStride / 2 < uvW) return false;

    std::lock_guard<std::mutex> lock(m_uploadMutex);
    auto* device = get_upload_device_locked();
    if (!device) return false;
    ID3D12Resource* resources[] = {static_cast<ID3D12Resource*>(yHandle), static_cast<ID3D12Resource*>(uvHandle)};
    const UINT widths[] = {UINT(width), UINT(uvW)};
    const UINT heights[] = {UINT(height), UINT(uvH)};
    const UINT rowSizes[] = {UINT(width), UINT(uvW) * 2};
    const UINT strides[] = {UINT(yStride), UINT(uvStride)};
    const uint8_t* sources[] = {yData, uvData};
    D3D12_RESOURCE_DESC desc[] = {resources[0]->GetDesc(), resources[1]->GetDesc()};
    const DXGI_FORMAT formats[] = {DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8G8_UNORM};
    for (int i = 0; i < 2; ++i)
        if (!is_device_resource(resources[i], device) ||
            desc[i].Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc[i].SampleDesc.Count != 1 ||
            desc[i].Width != widths[i] || desc[i].Height != heights[i] ||
            typeless_fmt_to_typed(desc[i].Format) != formats[i]) return false;
    auto* upload = get_or_create_upload_locked(index, device);
    if (!upload || upload->isMapped || !retire_upload_locked(*upload) ||
        m_uploadFence->GetCompletedValue() == UINT64_MAX) return false;
    auto& slot = *upload;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp[2]{};
    UINT64 total = 0;
    for (int i = 0; i < 2; ++i)
    {
        const UINT64 offset = (total + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1) &
            ~UINT64(D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1);
        UINT rows;
        UINT64 rowBytes, bytes;
        device->GetCopyableFootprints(&desc[i], 0, 1, offset, &fp[i], &rows, &rowBytes, &bytes);
        if (rows != heights[i] || rowBytes != rowSizes[i]) return false;
        total = offset + bytes;
    }
    if (!get_upload_resource(slot.uploadBuffer, total)) return false;
    D3D12_RANGE readRange{0, 0};
    void* mapped;
    if (FAILED(slot.uploadBuffer->Map(0, &readRange, &mapped))) return false;
    for (int i = 0; i < 2; ++i)
    {
        auto* dst = static_cast<uint8_t*>(mapped) + fp[i].Offset;
        const UINT pitch = fp[i].Footprint.RowPitch;
        if (pitch == strides[i] && pitch == rowSizes[i])
            memcpy(dst, sources[i], size_t(pitch) * heights[i]);
        else
            for (UINT row = 0; row < heights[i]; ++row)
                memcpy(dst + size_t(row) * pitch, sources[i] + size_t(row) * strides[i], rowSizes[i]);
    }
    slot.uploadBuffer->Unmap(0, nullptr);
    if (!reset_commands_locked(slot, device)) return false;

    D3D12_RESOURCE_BARRIER barriers[2]{};
    UnityGraphicsD3D12ResourceState states[2]{};
    for (int i = 0; i < 2; ++i)
    {
        barriers[i].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barriers[i].Transition.pResource = resources[i];
        barriers[i].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
        barriers[i].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
        states[i].resource = resources[i];
        states[i].expected = states[i].current = D3D12_RESOURCE_STATE_COMMON;
    }
    slot.cmdList->ResourceBarrier(2, barriers);
    for (int i = 0; i < 2; ++i)
    {
        D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
        src.pResource = slot.uploadBuffer.Get();
        src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint = fp[i];
        dst.pResource = resources[i];
        dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        slot.cmdList->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        barriers[i].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        barriers[i].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
    }
    slot.cmdList->ResourceBarrier(2, barriers);
    if (FAILED(slot.cmdList->Close()))
    {
        slot.cmdList.Reset();
        return false;
    }
    slot.inFlightTargets[0] = resources[0];
    slot.inFlightTargets[1] = resources[1];
    slot.fenceValue = s_d3d12->ExecuteCommandList(slot.cmdList.Get(), 2, states);
    return true;
}

void* RenderAPI_D3D12::BeginModifyTexture(void* handle, int w, int h, int* pitch)
{
    return BeginModifyTextureForStream(0, handle, w, h, pitch);
}

void RenderAPI_D3D12::EndModifyTexture(void* handle, int w, int h, int pitch, void* data)
{
    EndModifyTextureForStream(0, handle, w, h, pitch, data);
}

void* RenderAPI_D3D12::BeginModifyTextureForStream(int index, void* handle, int w, int h, int* pitch)
{
    if (index < 0 || !handle || !pitch || w <= 0 || h <= 0)
        return nullptr;
    std::lock_guard<std::mutex> lock(m_uploadMutex);
    auto* device = get_upload_device_locked();
    auto* resource = static_cast<ID3D12Resource*>(handle);
    if (!device || !is_device_resource(resource, device)) return nullptr;
    const auto desc = resource->GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
        desc.Width != UINT64(w) || desc.Height != UINT(h) || desc.SampleDesc.Count != 1)
        return nullptr;
    auto* upload = get_or_create_upload_locked(index, device);
    if (!upload || upload->isMapped || !retire_upload_locked(*upload) ||
        m_uploadFence->GetCompletedValue() == UINT64_MAX) return nullptr;
    auto& slot = *upload;
    UINT64 requiredBytes = 0, rowBytes = 0;
    UINT rows = 0;
    device->GetCopyableFootprints(&desc, 0, 1, 0, &slot.footprint, &rows, &rowBytes, &requiredBytes);
    if (rows != UINT(h) || rowBytes != UINT64(w) * 4 ||
        !get_upload_resource(slot.uploadBuffer, requiredBytes))
        return nullptr;
    void* data = nullptr;
    D3D12_RANGE readRange{0, 0};
    if (FAILED(slot.uploadBuffer->Map(0, &readRange, &data))) return nullptr;
    slot.isMapped = true;
    *pitch = static_cast<int>(slot.footprint.Footprint.RowPitch);
    return data;
}

void RenderAPI_D3D12::AbortModifyTextureForStream(int index, void*, void*)
{
    if (index < 0) return;
    std::lock_guard<std::mutex> lock(m_uploadMutex);
    const auto it = m_textureUploads.find(index);
    if (it != m_textureUploads.end() && it->second.front()) abort_modify_locked(*it->second.front());
}

void RenderAPI_D3D12::abort_modify_locked(StreamUploadSlot& slot)
{
    if (!slot.isMapped) return;
    slot.uploadBuffer->Unmap(0, nullptr);
    slot.isMapped = false;
}

bool RenderAPI_D3D12::EndModifyTextureForStream(int index, void* handle, int, int, int, void*)
{
    if (index < 0) return false;
    std::lock_guard<std::mutex> lock(m_uploadMutex);
    const auto it = m_textureUploads.find(index);
    if (it == m_textureUploads.end() || !it->second.front() || !it->second.front()->isMapped) return false;
    auto& slot = *it->second.front();
    abort_modify_locked(slot);
    auto* device = get_upload_device_locked();
    auto* resource = static_cast<ID3D12Resource*>(handle);
    if (!device || !resource || !is_device_resource(resource, device)) return false;

    D3D12_TEXTURE_COPY_LOCATION srcLoc = {};
    srcLoc.pResource = slot.uploadBuffer.Get();
    srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    srcLoc.PlacedFootprint = slot.footprint;

    D3D12_TEXTURE_COPY_LOCATION dstLoc = {};
    dstLoc.pResource = resource;
    dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dstLoc.SubresourceIndex = 0;

    if (!reset_commands_locked(slot, device)) return false;
    D3D12_RESOURCE_BARRIER barrier = CD3DX12_RESOURCE_BARRIER::Transition(
        resource, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST, 0);
    slot.cmdList->ResourceBarrier(1, &barrier);
    slot.cmdList->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    slot.cmdList->ResourceBarrier(1, &barrier);
    if (FAILED(slot.cmdList->Close()))
    {
        slot.cmdList.Reset();
        return false;
    }

    UnityGraphicsD3D12ResourceState resource_states = {};
    resource_states.resource = resource;
    resource_states.expected = D3D12_RESOURCE_STATE_COMMON;
    resource_states.current = D3D12_RESOURCE_STATE_COMMON;

    slot.inFlightTargets[0] = resource;
    slot.fenceValue = s_d3d12->ExecuteCommandList(slot.cmdList.Get(), 1, &resource_states);
    return true;
}

#endif // #if SUPPORT_D3D12
