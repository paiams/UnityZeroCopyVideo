Shader "UnityZeroCopyVideo/UnlitNV12"
{
    Properties
    {
        _MainTex ("Y or RGBA Texture", 2D) = "black" {}
        _UVTex ("UV Texture (NV12)", 2D) = "gray" {}
        [Toggle(USE_NV12)] _UseNV12 ("Use NV12 Shader Conversion", Float) = 1
        _ColorSpace ("Color Space (0=BT709, 1=BT601, 2=BT2020)", Float) = 0
        _FullRange ("Full Color Range (0=Limited, 1=Full)", Float) = 0
        [Toggle] _FlipVertical ("Flip Vertical", Float) = 1
    }

    SubShader
    {
        Tags { "RenderType"="Opaque" }
        LOD 100

        Pass
        {
            CGPROGRAM
            #pragma vertex vert
            #pragma fragment frag
            #pragma multi_compile _ USE_NV12
            #include "UnityCG.cginc"
            #include "NV12Decode.hlsl"

            sampler2D _MainTex;
            sampler2D _UVTex;
            float4 _MainTex_ST;
            float _ColorSpace;
            float _FullRange;
            float _FlipVertical;

            struct appdata
            {
                float4 vertex : POSITION;
                float2 uv : TEXCOORD0;
            };

            struct v2f
            {
                float4 vertex : SV_POSITION;
                float2 uv : TEXCOORD0;
            };

            v2f vert(appdata v)
            {
                v2f o;
                o.vertex = UnityObjectToClipPos(v.vertex);
                o.uv = TRANSFORM_TEX(v.uv, _MainTex);
                return o;
            }

            fixed4 frag(v2f i) : SV_Target
            {
                #ifdef USE_NV12
                return UZCV_SampleNV12(_MainTex, _UVTex, i.uv, _ColorSpace, _FullRange, _FlipVertical > 0.5);
                #else
                return tex2D(_MainTex, i.uv);
                #endif
            }
            ENDCG
        }
    }
}
