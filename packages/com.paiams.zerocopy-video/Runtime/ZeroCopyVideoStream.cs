using System;
using System.Runtime.InteropServices;
using System.Threading;
using UnityEngine;

namespace UnityZeroCopyVideo
{
    // Texture, material and disposal operations belong on Unity's main thread.
    public sealed class ZeroCopyVideoStream : IDisposable
    {
        private static readonly int MainTex = Shader.PropertyToID("_MainTex");
        private static readonly int UVTex = Shader.PropertyToID("_UVTex");
        private static readonly int UseNV12 = Shader.PropertyToID("_UseNV12");
        private static readonly int ColorSpace = Shader.PropertyToID("_ColorSpace");
        private static readonly int FullRange = Shader.PropertyToID("_FullRange");
        private static int lastRenderFrame = -1;

        private int handle;
        private Texture2D mainTexture;
        private Texture2D uvTexture;

        public int Handle => Volatile.Read(ref handle);
        // Elapsed since local packet enqueue for the last submitted picture, or -1 if unavailable.
        public long LiveFrameAgeUs => UzcvNative.uzcv_get_live_frame_age_us(Handle);
        public UzcvResult SetLiveFrameAgeLimitMs(int limitMs) => UzcvNative.uzcv_set_live_frame_age_limit_ms(Handle, limitMs);
        public Texture2D MainTexture => mainTexture;
        public Texture2D YTexture => OutputFormat == UzcvOutputFormat.NV12 ? mainTexture : null;
        public Texture2D UVTexture => uvTexture;
        public UzcvOutputFormat OutputFormat { get; }

        public ZeroCopyVideoStream(UzcvStreamConfig config)
        {
            uint abiVersion = UzcvNative.uzcv_get_abi_version();
            if (abiVersion != UzcvNative.AbiVersion)
                throw new InvalidOperationException($"Expected UnityZeroCopyVideo ABI {UzcvNative.AbiVersion}, got {abiVersion}.");

            config.StructSize = (uint)Marshal.SizeOf<UzcvStreamConfig>();
            handle = UzcvNative.uzcv_create_stream(in config);
            if (handle == UzcvNative.InvalidStream)
                throw new InvalidOperationException("Could not create a UnityZeroCopyVideo stream. Check the decoder configuration.");

            OutputFormat = config.OutputFormat;
        }

        public UzcvResult OpenUrl(string url)
        {
            int stream = Volatile.Read(ref handle);
            if (stream == UzcvNative.InvalidStream)
                return UzcvResult.InvalidStream;
            if (string.IsNullOrWhiteSpace(url))
                return UzcvResult.InvalidArgument;

            return UzcvNative.uzcv_open_url(stream, url);
        }

        public void CloseUrl()
        {
            int stream = Volatile.Read(ref handle);
            if (stream != UzcvNative.InvalidStream)
                UzcvNative.uzcv_close_url(stream);
        }

        public UzcvResult PushPacket(byte[] data, int length, long ptsUs = UzcvNative.PtsUnknown)
        {
            int stream = Volatile.Read(ref handle);
            if (stream == UzcvNative.InvalidStream)
                return UzcvResult.InvalidStream;
            if (data == null || length <= 0 || length > data.Length)
                return UzcvResult.InvalidArgument;

            return UzcvNative.uzcv_push_packet(stream, data, new UIntPtr((uint)length), ptsUs, 0);
        }

        public UzcvResult PushPacket(IntPtr data, int length, long ptsUs = UzcvNative.PtsUnknown)
        {
            int stream = Volatile.Read(ref handle);
            if (stream == UzcvNative.InvalidStream)
                return UzcvResult.InvalidStream;
            if (data == IntPtr.Zero || length <= 0)
                return UzcvResult.InvalidArgument;

            return UzcvNative.uzcv_push_packet(stream, data, new UIntPtr((uint)length), ptsUs, 0);
        }

        public bool TryGetStats(out UzcvStreamStats stats)
        {
            stats = default;
            int stream = Volatile.Read(ref handle);
            return stream != UzcvNative.InvalidStream && UzcvNative.uzcv_get_stats(stream, out stats) == UzcvResult.Ok;
        }

        public bool EnsureTextures(int width, int height)
        {
            if (handle == UzcvNative.InvalidStream || width <= 0 || height <= 0)
                return false;
            if (mainTexture && mainTexture.width == width && mainTexture.height == height)
                return true;

            bool nv12 = OutputFormat == UzcvOutputFormat.NV12;
            Texture2D nextMain = null;
            Texture2D nextUV = null;
            try
            {
                nextMain = CreateTexture(width, height, nv12 ? TextureFormat.R8 : TextureFormat.RGBA32, nv12);
                if (nv12)
                {
                    // The native uploader rounds up each chroma dimension for odd-sized frames.
                    nextUV = CreateTexture(width / 2 + width % 2, height / 2 + height % 2, TextureFormat.RG16, true);
                }

                IntPtr mainPtr = nextMain.GetNativeTexturePtr();
                UzcvResult result = nv12
                    ? UzcvNative.uzcv_set_nv12_textures(handle, mainPtr, nextUV.GetNativeTexturePtr(), width, height)
                    : UzcvNative.uzcv_set_rgba_texture(handle, mainPtr, width, height);
                if (result != UzcvResult.Ok)
                    return false;

                (mainTexture, nextMain) = (nextMain, mainTexture);
                (uvTexture, nextUV) = (nextUV, uvTexture);
                return true;
            }
            finally
            {
                UnityEngine.Object.Destroy(nextMain);
                UnityEngine.Object.Destroy(nextUV);
            }
        }

        public void ApplyToMaterial(Material mat, UzcvStreamStats stats)
        {
            bool nv12 = OutputFormat == UzcvOutputFormat.NV12;
            mat.SetTexture(MainTex, mainTexture);
            mat.SetTexture(UVTex, uvTexture);
            mat.SetFloat(UseNV12, nv12 ? 1f : 0f);
            if (nv12)
                mat.EnableKeyword("USE_NV12");
            else
                mat.DisableKeyword("USE_NV12");
            mat.SetFloat(ColorSpace, stats.ColorSpace);
            mat.SetFloat(FullRange, stats.FullRange);
        }

        public static void IssueRenderEvent()
        {
            int frame = Time.frameCount;
            if (lastRenderFrame == frame)
                return;

            IntPtr renderEventFunc = UzcvNative.uzcv_get_render_event_func();
            if (renderEventFunc == IntPtr.Zero)
                return;

            GL.IssuePluginEvent(renderEventFunc, UzcvNative.RenderEventUpdate);
            lastRenderFrame = frame;
        }

        [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.SubsystemRegistration)]
        private static void ResetRenderFrame() => lastRenderFrame = -1;

        public void Dispose()
        {
            int stream = Interlocked.Exchange(ref handle, UzcvNative.InvalidStream);
            if (stream == UzcvNative.InvalidStream)
                return;

            try
            {
                if (OutputFormat == UzcvOutputFormat.NV12)
                    UzcvNative.uzcv_set_nv12_textures(stream, IntPtr.Zero, IntPtr.Zero, 0, 0);
                else
                    UzcvNative.uzcv_set_rgba_texture(stream, IntPtr.Zero, 0, 0);
            }
            finally
            {
                try
                {
                    UzcvNative.uzcv_destroy_stream(stream);
                }
                finally
                {
                    UnityEngine.Object.Destroy(mainTexture);
                    UnityEngine.Object.Destroy(uvTexture);
                    mainTexture = null;
                    uvTexture = null;
                }
            }
        }

        private static Texture2D CreateTexture(int width, int height, TextureFormat format, bool linear)
        {
            var texture = new Texture2D(width, height, format, mipChain: false, linear: linear);
            try
            {
                texture.filterMode = FilterMode.Bilinear;
                texture.wrapMode = TextureWrapMode.Clamp;
                texture.Apply(false, false);
                return texture;
            }
            catch
            {
                UnityEngine.Object.Destroy(texture);
                throw;
            }
        }
    }
}
