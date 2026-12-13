# Custom SDK Adapter

This is a callback template, not a standalone demo. Install the native plugin and its dependencies first. Add `CustomSdkAdapterExample` to an active GameObject. Assign a material using the package’s `UnityZeroCopyVideo/UnlitNV12` shader to both the adapter and a visible renderer. Select H264 or HEVC to match the SDK’s Annex B bitstream.

## Managed SDK callback

Register the matching `OnExternalSdkPacket` overload in `OnEnable`. The callback can run on the SDK thread. Supply one complete Annex B access unit per call, including the required parameter sets at startup. Use microsecond timestamps or `UzcvNative.PtsUnknown`.

Forward an SDK-owned pointer with `stream.PushPacket(annexBData, size, ptsUs)`, or pass a managed byte array with the same arguments. Keep the buffer valid until the call returns. Native code copies the compressed input. Zero-copy refers to the decoded NV12 path, not the SDK buffer. Check the returned `UzcvResult` for submission failures.

On Unity’s main thread, the sample calls `EnsureTextures` using the decoded dimensions and binds `YTexture` and `UVTexture` to the material. For your own shader, pass these planes and the current `ColorSpace` and `FullRange` to the sampling helper in `NV12Decode.hlsl`. Adapt the material property names for your shader. The stream owns the textures and may replace them on resolution changes.

## Native C++ callback

Link your SDK bridge against UnityZeroCopyVideo and include `uzcv_api.h`. The Windows tarball provides `UnityZeroCopyVideo.lib` and the matching header under `Documentation~/native/` at the package root. Pass `stream.Handle` from C# to your bridge after creating the stream. Store it in the SDK callback context and forward each packet directly:

```cpp
#include "uzcv_api.h"

int32_t on_packet(uzcv_stream_t stream, const uint8_t* data, size_t size, int64_t pts_us)
{
    return uzcv_push_packet(stream, data, size, pts_us, 0);
}
```

Unregister the SDK callback and wait for in-flight calls to finish before disposing the stream in `OnDisable`. Give the bridge the new handle each time the component is enabled.
