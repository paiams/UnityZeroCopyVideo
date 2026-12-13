#include <new>
#include <climits>
#include <memory>
#include "RenderAPI.h"
#include "PlatformBase.h"

#if SUPPORT_D3D11

#include <d3d11.h>
#include "Unity/IUnityGraphicsD3D11.h"

// Adapted from Unity NativeRenderingPlugin (MIT, Copyright 2016 Unity Technologies).
class RenderAPI_D3D11 : public RenderAPI
{
public:
    void ProcessDeviceEvent(UnityGfxDeviceEventType type, IUnityInterfaces* interfaces) override
    {
        if (type == kUnityGfxDeviceEventInitialize)
        {
            auto* d3d = interfaces->Get<IUnityGraphicsD3D11>();
            m_Device = d3d ? d3d->GetDevice() : nullptr;
        }
        else if (type == kUnityGfxDeviceEventShutdown)
            m_Device = nullptr;
    }

    bool UploadNV12TextureForStream(int index, void* yHandle, void* uvHandle, int width, int height, const uint8_t* yData, int yStride, const uint8_t* uvData, int uvStride) override;
    void* BeginModifyTexture(void* textureHandle, int textureWidth, int textureHeight, int* outRowPitch) override;
    void AbortModifyTextureForStream(int, void*, void* dataPtr) override { delete[] static_cast<unsigned char*>(dataPtr); }
    void EndModifyTexture(void* textureHandle, int textureWidth, int textureHeight, int rowPitch, void* dataPtr) override;

private:
    ID3D11Device* m_Device = nullptr;
};

RenderAPI* CreateRenderAPI_D3D11()
{
    return new RenderAPI_D3D11();
}

bool RenderAPI_D3D11::UploadNV12TextureForStream(int index, void* yHandle, void* uvHandle, int width, int height, const uint8_t* yData, int yStride, const uint8_t* uvData, int uvStride)
{
    if (index < 0 || !yHandle || !uvHandle || !yData || !uvData || width <= 0 || height <= 0)
        return false;
    const int uvW = width / 2 + width % 2;
    const int uvH = height / 2 + height % 2;
    if (yStride < width || uvStride / 2 < uvW) return false;

    if (!m_Device) return false;
    auto* yTex = static_cast<ID3D11Texture2D*>(yHandle);
    auto* uvTex = static_cast<ID3D11Texture2D*>(uvHandle);
    D3D11_TEXTURE2D_DESC y{}, uv{};
    yTex->GetDesc(&y);
    uvTex->GetDesc(&uv);
    if (y.Width != UINT(width) || y.Height != UINT(height) || y.SampleDesc.Count != 1 ||
        (y.Format != DXGI_FORMAT_R8_UNORM && y.Format != DXGI_FORMAT_R8_TYPELESS) ||
        uv.Width != UINT(uvW) || uv.Height != UINT(uvH) || uv.SampleDesc.Count != 1 ||
        (uv.Format != DXGI_FORMAT_R8G8_UNORM && uv.Format != DXGI_FORMAT_R8G8_TYPELESS)) return false;
    ID3D11DeviceContext* ctx = nullptr;
    m_Device->GetImmediateContext(&ctx);
    if (!ctx) return false;
    ctx->UpdateSubresource(yTex, 0, nullptr, yData, yStride, 0);
    ctx->UpdateSubresource(uvTex, 0, nullptr, uvData, uvStride, 0);
    ctx->Release();
    return true;
}

void* RenderAPI_D3D11::BeginModifyTexture(void* textureHandle, int textureWidth, int textureHeight, int* outRowPitch)
{
    if (!m_Device || !textureHandle || !outRowPitch || textureWidth <= 0 || textureHeight <= 0 || textureWidth > INT_MAX / 4)
        return nullptr;
    D3D11_TEXTURE2D_DESC desc{};
    static_cast<ID3D11Texture2D*>(textureHandle)->GetDesc(&desc);
    if (desc.Width != UINT(textureWidth) || desc.Height != UINT(textureHeight)) return nullptr;
    const int rowPitch = textureWidth * 4;
    *outRowPitch = rowPitch;
    return new (std::nothrow) unsigned char[size_t(rowPitch) * textureHeight];
}

void RenderAPI_D3D11::EndModifyTexture(void* textureHandle, int, int, int rowPitch, void* dataPtr)
{
    std::unique_ptr<unsigned char[]> data(static_cast<unsigned char*>(dataPtr));
    if (!textureHandle || !data || !m_Device) return;
    ID3D11DeviceContext* ctx = nullptr;
    m_Device->GetImmediateContext(&ctx);
    if (!ctx) return;
    ctx->UpdateSubresource(static_cast<ID3D11Texture2D*>(textureHandle), 0, nullptr, data.get(), rowPitch, 0);
    ctx->Release();
}

#endif // SUPPORT_D3D11
