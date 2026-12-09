# Custom SDK Adapter

Add `CustomSdkAdapterExample` to an active GameObject. Assign a material using the package’s UnlitNV12 shader to both the adapter and a visible renderer. Select H264 or HEVC to match the SDK’s Annex B bitstream.

## Managed SDK callback

Register the matching `OnExternalSdkPacket` overload in `OnEnable`. The callback can run on the SDK thread. Forward an SDK-owned pointer with `stream.PushPacket(annexBData, size, ptsUs)`, or pass a managed byte array with the same arguments. Keep the buffer valid until the call returns. Use microsecond timestamps or `UzcvNative.PtsUnknown`. Check the returned `UzcvResult` for submission failures.

On Unity’s main thread, the sample calls `EnsureTextures` using the decoded dimensions and binds `YTexture` and `UVTexture` to the material. For your own shader, pass these planes and the current `ColorSpace` and `FullRange` to the sampling helper in `NV12Decode.hlsl`. Adapt the material property names for your shader. The stream owns the textures and may replace them on resolution changes.

## Native C++ callback

Link your SDK bridge against UnityZeroCopyVideo and include `uzcv_api.h`. Pass `stream.Handle` from C# to your bridge after creating the stream. Store it in the SDK callback context and forward each packet directly:

```cpp
#include "uzcv_api.h"

int32_t on_packet(uzcv_stream_t stream, const uint8_t* data, size_t size, int64_t pts_us)
{
    return uzcv_push_packet(stream, data, size, pts_us, 0);
}
```

Unregister the SDK callback and wait for in-flight calls to finish before disposing the stream in `OnDisable`. Give the bridge the new handle each time the component is enabled.
