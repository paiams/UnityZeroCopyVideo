using System;
using System.Runtime.InteropServices;
using UnityEngine;

namespace UnityZeroCopyVideo
{
    public enum UzcvResult : int
    {
        Ok = 0,
        InvalidArgument = -1,
        InvalidStream = -2,
        Unsupported = -3,
        Failed = -4
    }

    public enum UzcvCodec : int
    {
        Auto = 0,
        H264 = 1,
        HEVC = 2
    }

    public enum UzcvBackend : int
    {
        Auto = 0,
        CUDA = 1,
        D3D12VA = 2,
        D3D11VA = 3,
        Vulkan = 4,
        Metal = 5,
        Software = 6
    }

    public enum UzcvOutputFormat : int
    {
        RGBA = 0,
        NV12 = 1
    }

    public enum UzcvLogLevel : int
    {
        Debug = 0,
        Info = 1,
        Warning = 2,
        Error = 3
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct UzcvStreamConfig
    {
        public uint StructSize;
        public UzcvCodec Codec;
        public UzcvBackend PreferredBackend;
        public UzcvOutputFormat OutputFormat;
        public int EnableZeroCopy;
        public int MaxQueuedFrames;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct UzcvStreamStats
    {
        public ulong PacketsReceived;
        public ulong FramesDecoded;
        public ulong FramesRendered;
        public ulong FramesDropped;
        public ulong PacketsDropped;
        public int Width;
        public int Height;
        public UzcvBackend ActiveBackend;
        public int ZeroCopyActive;
        public int ColorSpace;
        public int FullRange;
        public int QueuedFrames;
    }

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    public delegate void UzcvLogCallback(int level, IntPtr message);

    public static class UzcvNative
    {
        public const uint AbiVersion = 1;
        public const int InvalidStream = -1;
        public const long PtsUnknown = long.MinValue;
        public const int RenderEventUpdate = 1;

#if UNITY_IOS && !UNITY_EDITOR
        private const string Library = "__Internal";
#else
        private const string Library = "UnityZeroCopyVideo";
#endif
        private static readonly UzcvLogCallback UnityLogCallback = ForwardUnityLog;

        [DllImport(Library, CallingConvention = CallingConvention.StdCall, ExactSpelling = true)]
        public static extern uint uzcv_get_abi_version();

        [DllImport(Library, CallingConvention = CallingConvention.StdCall, ExactSpelling = true)]
        public static extern void uzcv_set_log_callback(UzcvLogCallback callback);

        [DllImport(Library, CallingConvention = CallingConvention.StdCall, ExactSpelling = true)]
        public static extern int uzcv_create_stream(in UzcvStreamConfig config);

        [DllImport(Library, CallingConvention = CallingConvention.StdCall, ExactSpelling = true)]
        public static extern void uzcv_destroy_stream(int stream);

        [DllImport(Library, CallingConvention = CallingConvention.StdCall, ExactSpelling = true)]
        public static extern UzcvResult uzcv_push_packet(int stream, [In] byte[] data, UIntPtr size, long ptsUs, uint flags);

        [DllImport(Library, CallingConvention = CallingConvention.StdCall, ExactSpelling = true)]
        public static extern UzcvResult uzcv_push_packet(int stream, IntPtr data, UIntPtr size, long ptsUs, uint flags);

        [DllImport(Library, CallingConvention = CallingConvention.StdCall, ExactSpelling = true)]
        public static extern UzcvResult uzcv_open_url(int stream, [MarshalAs(UnmanagedType.LPUTF8Str)] string url);

        [DllImport(Library, CallingConvention = CallingConvention.StdCall, ExactSpelling = true)]
        public static extern void uzcv_close_url(int stream);

        [DllImport(Library, CallingConvention = CallingConvention.StdCall, ExactSpelling = true)]
        public static extern UzcvResult uzcv_set_rgba_texture(int stream, IntPtr texture, int width, int height);

        [DllImport(Library, CallingConvention = CallingConvention.StdCall, ExactSpelling = true)]
        public static extern UzcvResult uzcv_set_nv12_textures(int stream, IntPtr yTexture, IntPtr uvTexture, int width, int height);

        [DllImport(Library, CallingConvention = CallingConvention.StdCall, ExactSpelling = true)]
        public static extern UzcvResult uzcv_get_stats(int stream, out UzcvStreamStats stats);

        [DllImport(Library, CallingConvention = CallingConvention.StdCall, ExactSpelling = true)]
        public static extern long uzcv_get_live_frame_age_us(int stream);

        [DllImport(Library, CallingConvention = CallingConvention.StdCall, ExactSpelling = true)]
        public static extern UzcvResult uzcv_set_live_frame_age_limit_ms(int stream, int limitMs);

        [DllImport(Library, CallingConvention = CallingConvention.StdCall, ExactSpelling = true)]
        public static extern IntPtr uzcv_get_render_event_func();

        // Uninstall before unloading or reloading the scripting domain.
        public static void InstallUnityLogBridge() => uzcv_set_log_callback(UnityLogCallback);

        public static void UninstallUnityLogBridge() => uzcv_set_log_callback(null);

        [AOT.MonoPInvokeCallback(typeof(UzcvLogCallback))]
        private static void ForwardUnityLog(int level, IntPtr message)
        {
            string text = Marshal.PtrToStringUTF8(message);
            switch ((UzcvLogLevel)level)
            {
                case UzcvLogLevel.Error:
                    Debug.LogError(text);
                    break;
                case UzcvLogLevel.Warning:
                    Debug.LogWarning(text);
                    break;
                default:
                    Debug.Log(text);
                    break;
            }
        }
    }
}
