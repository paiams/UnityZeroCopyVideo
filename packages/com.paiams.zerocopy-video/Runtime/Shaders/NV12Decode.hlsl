#ifndef UZCV_NV12_DECODE_INCLUDED
#define UZCV_NV12_DECODE_INCLUDED

// Reusable NV12 (R8 Y + RG16 interleaved UV) -> RGB shader helper.
// Supports BT.709 (0), BT.601 (1), BT.2020 (2) and Limited (0) / Full (1) range.
fixed4 UZCV_SampleNV12(
    sampler2D yTex,
    sampler2D uvTex,
    float2 uv,
    float colorSpace,
    float fullRange,
    bool flipVertical)
{
    float2 sampleUV = flipVertical ? float2(uv.x, 1.0 - uv.y) : uv;
    float Y = tex2D(yTex, sampleUV).r;
    float2 UV = tex2D(uvTex, sampleUV).rg;

    float y = Y;
    float u = UV.x - 128.0 / 255.0;
    float v = UV.y - 128.0 / 255.0;

    if (fullRange <= 0.5)
    {
        y = (Y - 16.0 / 255.0) * (255.0 / 219.0);
        u *= 255.0 / 224.0;
        v *= 255.0 / 224.0;
    }

    float3 rgb;
    if (colorSpace > 1.5)
        rgb = float3(y + 1.4746 * v, y - 0.164553 * u - 0.571353 * v, y + 1.8814 * u); // BT.2020
    else if (colorSpace > 0.5)
        rgb = float3(y + 1.402 * v, y - 0.344136 * u - 0.714136 * v, y + 1.772 * u);   // BT.601
    else
        rgb = float3(y + 1.5748 * v, y - 0.187324 * u - 0.468124 * v, y + 1.8556 * u); // BT.709

    rgb = saturate(rgb);
    #ifndef UNITY_COLORSPACE_GAMMA
    rgb = GammaToLinearSpace(rgb);
    #endif
    return fixed4(rgb, 1.0);
}

#endif // UZCV_NV12_DECODE_INCLUDED
