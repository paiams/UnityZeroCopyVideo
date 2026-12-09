#include "RenderAPI.h"
#include "PlatformBase.h"

#if SUPPORT_METAL

#include "Unity/IUnityGraphicsMetal.h"
#import <Foundation/Foundation.h>
#import <CoreVideo/CoreVideo.h>
#import <Metal/Metal.h>

#include <atomic>
#include <cstring>
#include <limits>
#include <unordered_map>

namespace
{
constexpr MTLOrigin origin = {0, 0, 0};

struct Upload
{
    ~Upload()
    {
        if (yPlane) CFRelease(yPlane);
        if (uvPlane) CFRelease(uvPlane);
    }

    std::atomic<MTLCommandBufferStatus> status{MTLCommandBufferStatusNotEnqueued};
    std::shared_ptr<void> frameOwner;
    CVMetalTextureRef yPlane = nullptr;
    CVMetalTextureRef uvPlane = nullptr;
    id<MTLBuffer> buffer = nil;
    id<MTLTexture> y = nil;
    id<MTLTexture> uv = nil;
};

void CopyBufferToTexture(id<MTLBlitCommandEncoder> blit, id<MTLBuffer> buffer, size_t offset,
    size_t rowPitch, id<MTLTexture> texture)
{
    [blit copyFromBuffer:buffer sourceOffset:offset sourceBytesPerRow:rowPitch sourceBytesPerImage:0
              sourceSize:MTLSizeMake(texture.width, texture.height, 1)
                toTexture:texture destinationSlice:0 destinationLevel:0 destinationOrigin:origin];
}

void CopyTexture(id<MTLBlitCommandEncoder> blit, id<MTLTexture> source, id<MTLTexture> destination)
{
    [blit copyFromTexture:source sourceSlice:0 sourceLevel:0 sourceOrigin:origin
              sourceSize:MTLSizeMake(destination.width, destination.height, 1)
               toTexture:destination destinationSlice:0 destinationLevel:0 destinationOrigin:origin];
}

void PackRows(uint8_t* dst, const uint8_t* src, size_t rowBytes, size_t stride, size_t height)
{
    for (size_t row = 0; row < height; ++row)
        std::memcpy(dst + row * rowBytes, src + row * stride, rowBytes);
}

class RenderAPI_Metal final : public RenderAPI
{
public:
    void ProcessDeviceEvent(UnityGfxDeviceEventType type, IUnityInterfaces* interfaces) override
    {
        if (type == kUnityGfxDeviceEventInitialize)
        {
            m_graphics = interfaces->Get<IUnityGraphicsMetal>();
            m_device = m_graphics ? m_graphics->MetalDevice() : nil;
            if (m_device)
                CVMetalTextureCacheCreate(kCFAllocatorDefault, nullptr, m_device, nullptr, &m_textureCache);
        }
        else if (type == kUnityGfxDeviceEventShutdown)
        {
            ReleaseCompletedUploads(true);
            m_rgbaStaging.clear();
            if (m_textureCache)
            {
                CVMetalTextureCacheFlush(m_textureCache, 0);
                CFRelease(m_textureCache);
                m_textureCache = nullptr;
            }
            m_device = nil;
            m_graphics = nullptr;
        }
    }

    CopyResult CopyMetalNV12TextureForStream(int stream, void* pixelBufferHandle,
        const std::shared_ptr<void>& owner, void* yHandle, void* uvHandle, int width, int height) override
    {
        @autoreleasepool
        {
            id<MTLTexture> y = (__bridge id<MTLTexture>)yHandle;
            id<MTLTexture> uv = (__bridge id<MTLTexture>)uvHandle;
            if (!m_textureCache || !pixelBufferHandle || !owner || !ValidateNv12(y, uv, width, height))
                return CopyResult::Failed;

            id<MTLCommandBuffer> cmd = CurrentCommandBuffer();
            if (!cmd || IsStreamUploadPending(stream))
                return CopyResult::Pending;

            auto upload = NewUpload();
            if (!upload)
                return CopyResult::Failed;
            upload->frameOwner = owner;
            upload->y = y;
            upload->uv = uv;

            auto pixelBuffer = static_cast<CVPixelBufferRef>(pixelBufferHandle);
            if (CVPixelBufferGetPlaneCount(pixelBuffer) != 2 ||
                !ImportPlane(pixelBuffer, 0, y, &upload->yPlane) ||
                !ImportPlane(pixelBuffer, 1, uv, &upload->uvPlane))
                return CopyResult::Failed;

            id<MTLBlitCommandEncoder> blit = BeginBlit(stream, cmd, upload);
            if (!blit)
                return CopyResult::Failed;

            CopyTexture(blit, CVMetalTextureGetTexture(upload->yPlane), y);
            CopyTexture(blit, CVMetalTextureGetTexture(upload->uvPlane), uv);
            EndBlit(blit, cmd, upload);
            if (++m_imports % 64 == 0)
                CVMetalTextureCacheFlush(m_textureCache, 0);
            return CopyResult::Submitted;
        }
    }

    bool UploadNV12TextureForStream(int stream, void* yHandle, void* uvHandle, int width, int height,
        const uint8_t* yData, int yStride, const uint8_t* uvData, int uvStride) override
    {
        @autoreleasepool
        {
            id<MTLTexture> y = (__bridge id<MTLTexture>)yHandle;
            id<MTLTexture> uv = (__bridge id<MTLTexture>)uvHandle;
            if (!ValidateNv12(y, uv, width, height) || !yData || !uvData ||
                yStride < width || uvStride / 2 < width / 2 + width % 2)
                return false;

            id<MTLCommandBuffer> cmd = CurrentCommandBuffer();
            if (!cmd || IsStreamUploadPending(stream))
                return false;

            const size_t ySize = y.width * y.height;
            const size_t uvOffset = (ySize + 1) & ~size_t{1};
            const size_t uvRowBytes = uv.width * 2;
            auto upload = NewUpload();
            if (!upload)
                return false;
            upload->y = y;
            upload->uv = uv;
            upload->buffer = [m_device newBufferWithLength:uvOffset + uvRowBytes * uv.height
                                                    options:MTLResourceStorageModeShared];
            if (!upload->buffer)
                return false;

            auto* bytes = static_cast<uint8_t*>(upload->buffer.contents);
            PackRows(bytes, yData, y.width, yStride, y.height);
            PackRows(bytes + uvOffset, uvData, uvRowBytes, uvStride, uv.height);

            id<MTLBlitCommandEncoder> blit = BeginBlit(stream, cmd, upload);
            if (!blit)
                return false;
            CopyBufferToTexture(blit, upload->buffer, 0, y.width, y);
            CopyBufferToTexture(blit, upload->buffer, uvOffset, uvRowBytes, uv);
            EndBlit(blit, cmd, upload);
            return true;
        }
    }

    void* BeginModifyTexture(void* texture, int width, int height, int* rowPitch) override
    {
        return BeginModifyTextureForStream(UZCV_INVALID_STREAM, texture, width, height, rowPitch);
    }

    void EndModifyTexture(void* texture, int width, int height, int rowPitch, void* data) override
    {
        EndModifyTextureForStream(UZCV_INVALID_STREAM, texture, width, height, rowPitch, data);
    }

    void* BeginModifyTextureForStream(int stream, void* handle, int width, int height, int* rowPitch) override
    {
        @autoreleasepool
        {
            id<MTLTexture> texture = (__bridge id<MTLTexture>)handle;
            if (!rowPitch || !ValidateRgba(texture, width, height) || !CurrentCommandBuffer() ||
                IsStreamUploadPending(stream) || m_rgbaStaging.count(stream))
                return nullptr;

            const int pitch = width * 4;
            id<MTLBuffer> buffer = [m_device newBufferWithLength:static_cast<size_t>(pitch) * height
                                                        options:MTLResourceStorageModeShared];
            if (!buffer)
                return nullptr;
            try
            {
                m_rgbaStaging.emplace(stream, buffer);
            }
            catch (const std::bad_alloc&)
            {
                return nullptr;
            }
            *rowPitch = pitch;
            return buffer.contents;
        }
    }

    bool EndModifyTextureForStream(int stream, void* handle, int width, int height, int rowPitch, void* data) override
    {
        @autoreleasepool
        {
            auto staging = m_rgbaStaging.extract(stream);
            if (staging.empty())
                return false;

            id<MTLBuffer> buffer = staging.mapped();
            id<MTLTexture> texture = (__bridge id<MTLTexture>)handle;
            if (!ValidateRgba(texture, width, height) || buffer.contents != data || rowPitch != width * 4 ||
                buffer.length != static_cast<size_t>(rowPitch) * height)
                return false;

            id<MTLCommandBuffer> cmd = CurrentCommandBuffer();
            if (!cmd || IsStreamUploadPending(stream))
                return false;

            auto upload = NewUpload();
            if (!upload)
                return false;
            upload->buffer = buffer;
            upload->y = texture;
            id<MTLBlitCommandEncoder> blit = BeginBlit(stream, cmd, upload);
            if (!blit)
                return false;
            CopyBufferToTexture(blit, buffer, 0, rowPitch, texture);
            EndBlit(blit, cmd, upload);
            return true;
        }
    }

    void AbortModifyTextureForStream(int stream, void*, void* data) override
    {
        const auto it = m_rgbaStaging.find(stream);
        if (it != m_rgbaStaging.end() && [it->second contents] == data)
            m_rgbaStaging.erase(it);
    }

    bool IsStreamUploadPending(int stream) override
    {
        return m_uploads.count(stream) != 0;
    }

    void RetireStreamUpload(int stream) override
    {
        m_rgbaStaging.erase(stream);
        // The command buffer owns the upload through completion.
        m_uploads.erase(stream);
    }

    void ReleaseCompletedUploads(bool retirePending) override
    {
        if (retirePending)
        {
            m_uploads.clear();
            return;
        }
        for (auto it = m_uploads.begin(); it != m_uploads.end();)
        {
            const auto status = it->second->status.load();
            if (status == MTLCommandBufferStatusError)
                NSLog(@"UnityZeroCopyVideo: Metal upload failed for stream %d.", it->first);
            if (status == MTLCommandBufferStatusCompleted || status == MTLCommandBufferStatusError)
                it = m_uploads.erase(it);
            else
                ++it;
        }
    }

private:
    bool ValidateTexture(id<MTLTexture> texture, int width, int height) const
    {
        return texture && width > 0 && height > 0 && texture.device == m_device &&
            texture.textureType == MTLTextureType2D && texture.sampleCount == 1 && !texture.framebufferOnly &&
            texture.width == static_cast<size_t>(width) && texture.height == static_cast<size_t>(height);
    }

    bool ValidateNv12(id<MTLTexture> y, id<MTLTexture> uv, int width, int height) const
    {
        return ValidateTexture(y, width, height) && y.pixelFormat == MTLPixelFormatR8Unorm &&
            ValidateTexture(uv, width / 2 + width % 2, height / 2 + height % 2) &&
            uv.pixelFormat == MTLPixelFormatRG8Unorm;
    }

    bool ValidateRgba(id<MTLTexture> texture, int width, int height) const
    {
        return width <= std::numeric_limits<int>::max() / 4 && ValidateTexture(texture, width, height) &&
            (texture.pixelFormat == MTLPixelFormatRGBA8Unorm || texture.pixelFormat == MTLPixelFormatRGBA8Unorm_sRGB);
    }

    bool ImportPlane(CVPixelBufferRef pixelBuffer, size_t plane, id<MTLTexture> destination, CVMetalTextureRef* wrapper)
    {
        if (CVPixelBufferGetWidthOfPlane(pixelBuffer, plane) < destination.width ||
            CVPixelBufferGetHeightOfPlane(pixelBuffer, plane) < destination.height ||
            CVMetalTextureCacheCreateTextureFromImage(kCFAllocatorDefault, m_textureCache, pixelBuffer, nullptr,
                destination.pixelFormat, destination.width, destination.height, plane, wrapper) != kCVReturnSuccess ||
            !*wrapper)
            return false;

        id<MTLTexture> source = CVMetalTextureGetTexture(*wrapper);
        return ValidateTexture(source, static_cast<int>(destination.width), static_cast<int>(destination.height)) &&
            source.pixelFormat == destination.pixelFormat;
    }

    id<MTLCommandBuffer> CurrentCommandBuffer() const
    {
        return m_graphics ? m_graphics->CurrentCommandBuffer() : nil;
    }

    static std::shared_ptr<Upload> NewUpload()
    {
        try
        {
            return std::make_shared<Upload>();
        }
        catch (const std::bad_alloc&)
        {
            return {};
        }
    }

    id<MTLBlitCommandEncoder> BeginBlit(int stream, id<MTLCommandBuffer> cmd, const std::shared_ptr<Upload>& upload)
    {
        try
        {
            if (!m_uploads.emplace(stream, upload).second)
                return nil;
        }
        catch (const std::bad_alloc&)
        {
            return nil;
        }

        m_graphics->EndCurrentCommandEncoder();
        id<MTLBlitCommandEncoder> blit = [cmd blitCommandEncoder];
        if (!blit)
            m_uploads.erase(stream);
        return blit;
    }

    static void EndBlit(id<MTLBlitCommandEncoder> blit, id<MTLCommandBuffer> cmd, std::shared_ptr<Upload> upload)
    {
        [blit endEncoding];
        [cmd addCompletedHandler:^(id<MTLCommandBuffer> completed) {
            upload->status.store(completed.status);
        }];
    }

    IUnityGraphicsMetal* m_graphics = nullptr;
    id<MTLDevice> m_device = nil;
    CVMetalTextureCacheRef m_textureCache = nullptr;
    unsigned m_imports = 0;
    std::unordered_map<int, id<MTLBuffer>> m_rgbaStaging;
    std::unordered_map<int, std::shared_ptr<Upload>> m_uploads;
};
}

RenderAPI* CreateRenderAPI_Metal()
{
    return new RenderAPI_Metal();
}

#endif
