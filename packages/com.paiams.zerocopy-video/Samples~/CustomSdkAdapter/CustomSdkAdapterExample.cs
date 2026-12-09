using System;
using UnityEngine;

namespace UnityZeroCopyVideo.Samples
{
    public sealed class CustomSdkAdapterExample : MonoBehaviour
    {
        [SerializeField] private Material targetMaterial = null;
        [SerializeField] private UzcvCodec codec = UzcvCodec.H264;
        private readonly object packetLock = new object();
        private ZeroCopyVideoStream stream;

        private void OnEnable()
        {
            lock (packetLock)
                stream = new ZeroCopyVideoStream(new UzcvStreamConfig
                {
                    Codec = codec,
                    OutputFormat = UzcvOutputFormat.NV12,
                    EnableZeroCopy = 1
                });
            // Register the SDK callback here, after publishing the stream.
        }

        public UzcvResult OnExternalSdkPacket(IntPtr annexBData, int size, long ptsUs)
        {
            lock (packetLock)
                return stream?.PushPacket(annexBData, size, ptsUs) ?? UzcvResult.InvalidStream;
        }

        public UzcvResult OnExternalSdkPacket(byte[] annexBData, int size, long ptsUs)
        {
            lock (packetLock)
                return stream?.PushPacket(annexBData, size, ptsUs) ?? UzcvResult.InvalidStream;
        }

        private void Update()
        {
            if (!targetMaterial || stream == null || !stream.TryGetStats(out var stats)
                || !stream.EnsureTextures(stats.Width, stats.Height))
                return;

            targetMaterial.SetTexture("_MainTex", stream.YTexture);
            targetMaterial.SetTexture("_UVTex", stream.UVTexture);
            targetMaterial.SetFloat("_ColorSpace", stats.ColorSpace);
            targetMaterial.SetFloat("_FullRange", stats.FullRange);
            targetMaterial.SetFloat("_UseNV12", 1f);
            targetMaterial.EnableKeyword("USE_NV12");
        }

        private void LateUpdate() => ZeroCopyVideoStream.IssueRenderEvent();

        private void OnDisable()
        {
            // Unregister and drain SDK callbacks here before disposing the stream.
            lock (packetLock)
            {
                stream?.Dispose();
                stream = null;
            }
        }
    }
}
