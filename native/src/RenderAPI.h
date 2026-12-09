#pragma once

#include "Unity/IUnityGraphics.h"
#include "uzcv_api.h"

#include <memory>
#include <stddef.h>
#include <stdint.h>

struct IUnityInterfaces;
struct VulkanExternalMemorySlot;

// Graphics abstraction layer for the Unity native rendering plugin.
// Implementations live in RenderAPI_D3D12.cpp, RenderAPI_D3D11.cpp, etc.
class RenderAPI
{
public:
	virtual ~RenderAPI() { }

	// Process general event like initialization, shutdown, device loss/reset etc.
	virtual void ProcessDeviceEvent(UnityGfxDeviceEventType type, IUnityInterfaces* interfaces) = 0;

	// Is the API using "reversed" (1.0 at near plane, 0.0 at far plane) depth buffer?
	virtual bool GetUsesReverseZ() { return false; }

	// Sample geometry draw (kept for compatibility with sample backends)
	virtual void DrawSimpleTriangles(const float[16], int, const void*) {}

	// Single-stream RGBA texture modification interface (implemented by all backends)
	virtual void* BeginModifyTexture(void* textureHandle, int textureWidth, int textureHeight, int* outRowPitch) = 0;
	virtual void EndModifyTexture(void* textureHandle, int textureWidth, int textureHeight, int rowPitch, void* dataPtr) = 0;

	// Multi-stream RGBA texture modification interface with safe abort support.
	virtual void* BeginModifyTextureForStream(int /*streamIndex*/, void* textureHandle, int textureWidth, int textureHeight, int* outRowPitch)
	{
		return BeginModifyTexture(textureHandle, textureWidth, textureHeight, outRowPitch);
	}
	virtual bool EndModifyTextureForStream(int /*streamIndex*/, void* textureHandle, int textureWidth, int textureHeight, int rowPitch, void* dataPtr)
	{
		EndModifyTexture(textureHandle, textureWidth, textureHeight, rowPitch, dataPtr);
		return true;
	}
	virtual void AbortModifyTextureForStream(int /*streamIndex*/, void* /*textureHandle*/, void* /*dataPtr*/)
	{
	}

	// Multi-stream dual-plane NV12 CPU-to-GPU upload (Y = R8_UNORM, UV = R8G8_UNORM).
	virtual bool UploadNV12TextureForStream(
		int /*streamIndex*/,
		void* /*yTextureHandle*/,
		void* /*uvTextureHandle*/,
		int /*width*/,
		int /*height*/,
		const uint8_t* /*yData*/,
		int /*yStride*/,
		const uint8_t* /*uvData*/,
		int /*uvStride*/)
	{
		return false;
	}

	// Copy GPU-resident NV12 from a planar texture or two separate plane textures into Unity textures.
	enum class CopyResult { Submitted, Pending, Failed };
	virtual CopyResult CopyMetalNV12TextureForStream(int, void*, const std::shared_ptr<void>&,
		void*, void*, int, int)
	{
		return CopyResult::Failed;
	}

	virtual CopyResult CopyVulkanNV12TextureForStream(const std::shared_ptr<VulkanExternalMemorySlot>&,
		void*, void*, int, int)
	{
		return CopyResult::Failed;
	}

	virtual CopyResult CopyD3D12NV12TextureForStream(
		int /*streamIndex*/,
		void* /*srcTexture*/,
		void* /*srcUVTexture*/,
		int /*srcArraySlice*/,
		void* /*srcSyncFence*/,
		uint64_t /*srcSyncFenceValue*/,
		std::shared_ptr<void> /*frameOwner*/,
		void* /*dstYTexture*/,
		void* /*dstUVTexture*/,
		int /*width*/,
		int /*height*/)
	{
		return CopyResult::Failed;
	}

	virtual void* GetSharedD3D12Device() { return nullptr; }
	virtual void RetireStreamUpload(int /*streamIndex*/) {}
	virtual bool IsStreamUploadPending(int /*streamIndex*/) { return false; }
	virtual void ReleaseCompletedUploads(bool /*retirePending*/) {}

	// Vertex buffer modification (sample compatibility)
	virtual void* BeginModifyVertexBuffer(void*, size_t*) { return nullptr; }
	virtual void EndModifyVertexBuffer(void*) {}

	// --------------------------------------------------------------------------
	// DX12 plugin specific functions
	// --------------------------------------------------------------------------
	virtual void drawToPluginTexture() {}
	virtual void drawToRenderTexture() {}
	virtual void* getRenderTexture() { return nullptr; }
	virtual void setRenderTextureResource(UnityRenderBuffer rb) {}
	virtual bool isSwapChainAvailable() { return false; }
	virtual unsigned int getPresentFlags() { return 0; }
	virtual unsigned int getSyncInterval() { return 0; }
	virtual unsigned int getBackbufferWidth() { return 0; }
	virtual unsigned int getBackbufferHeight() { return 0; }
};

// Create a graphics API implementation instance for the given API type.
RenderAPI* CreateRenderAPI(UnityGfxRenderer apiType);
