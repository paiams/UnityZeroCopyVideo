using System;
using System.Threading;
using UnityEngine;

namespace UnityZeroCopyVideo
{
    public sealed class ZeroCopyVideoPlayer : MonoBehaviour
    {
        private static readonly int FlipVerticalProperty = Shader.PropertyToID("_FlipVertical");
        private const string VideoShader = "UnityZeroCopyVideo/UnlitNV12";
        private const string MainTex = "_MainTex";

        public UzcvCodec Codec = UzcvCodec.H264;
        public UzcvBackend PreferredBackend = UzcvBackend.Auto;
        public UzcvOutputFormat OutputFormat = UzcvOutputFormat.NV12;
        public bool EnableZeroCopy = true;
        [Min(0)] public int MaxQueuedFrames;
        [Tooltip("Hide a stalled raw input after this many seconds without a texture update. Set to 0 to hold the last frame.")]
        [Min(0)] public float RawFrameTimeout = 2f;
        [Tooltip("Discard and hide raw and live URL pictures older than this many milliseconds since packet enqueue. Zero disables this limit.")]
        [Min(0)] public int MaxLiveFrameAgeMs;
        public string SourceUrl;
        public Renderer TargetRenderer;
        public bool FlipVertical = true;

        private ZeroCopyVideoStream stream;
        private Renderer boundRenderer;
        private Material originalMaterial;
        private Material videoMaterial;
        private Vector2 originalScale;
        private Vector2 originalOffset;
        private bool urlSelected;
        private int appliedAgeLimitMs;
        private double lastRenderTime;

        public UzcvStreamStats LatestStats { get; private set; }
        public bool IsOpen => Volatile.Read(ref stream) != null;
        public long LiveFrameAgeUs => Volatile.Read(ref stream)?.LiveFrameAgeUs ?? -1;

        public void Open()
        {
            if (IsOpen)
                return;

            if (string.IsNullOrEmpty(SourceUrl))
            {
                CreateStream();
                return;
            }

            UzcvResult result = OpenUrl(SourceUrl);
            if (result != UzcvResult.Ok)
            {
                Close();
                throw new InvalidOperationException($"Could not open the UnityZeroCopyVideo source: {result}.");
            }
        }

        public UzcvResult OpenUrl(string url)
        {
            if (string.IsNullOrWhiteSpace(url))
                return UzcvResult.InvalidArgument;
            if (!IsOpen)
                CreateStream();

            var result = stream.OpenUrl(url);
            if (result == UzcvResult.Ok)
            {
                urlSelected = true;
                ResetPresentation();
            }
            return result;
        }

        public void CloseUrl()
        {
            if (!urlSelected) return;
            stream?.CloseUrl();
            urlSelected = false;
            ResetPresentation();
        }

        private void CreateStream()
        {
            if (!isActiveAndEnabled)
                throw new InvalidOperationException("Enable the ZeroCopyVideoPlayer before opening a stream.");

            var config = new UzcvStreamConfig
            {
                Codec = Codec,
                PreferredBackend = PreferredBackend,
                OutputFormat = OutputFormat,
                EnableZeroCopy = EnableZeroCopy ? 1 : 0,
                MaxQueuedFrames = MaxQueuedFrames
            };
            Volatile.Write(ref stream, new ZeroCopyVideoStream(config));
        }

        public void Close()
        {
            var closingStream = Interlocked.Exchange(ref stream, null);
            appliedAgeLimitMs = 0;
            urlSelected = false;
            ResetPresentation();
            closingStream?.Dispose();
        }

        private void ResetPresentation()
        {
            if (videoMaterial) ReleaseMaterial();
            LatestStats = default;
        }

        public UzcvResult PushPacket(byte[] data, int length, long ptsUs = UzcvNative.PtsUnknown)
        {
            return Volatile.Read(ref stream)?.PushPacket(data, length, ptsUs) ?? UzcvResult.InvalidStream;
        }

        private void Update()
        {
            var currentStream = stream;
            if (currentStream == null)
                return;
            int limitMs = Math.Max(0, MaxLiveFrameAgeMs);
            if (limitMs != appliedAgeLimitMs && currentStream.SetLiveFrameAgeLimitMs(limitMs) == UzcvResult.Ok)
                appliedAgeLimitMs = limitMs;
            if (!currentStream.TryGetStats(out var stats))
            {
                ResetPresentation();
                return;
            }

            double now = Time.unscaledTimeAsDouble;
            if (stats.FramesRendered != LatestStats.FramesRendered) lastRenderTime = now;
            LatestStats = stats;
            if (videoMaterial && boundRenderer != TargetRenderer)
                ReleaseMaterial();

            // Bind before the first upload, but do not display an old texture across source changes.
            if (stats.Width <= 0 || stats.Height <= 0 || !currentStream.EnsureTextures(stats.Width, stats.Height) ||
                stats.FramesRendered == 0 || (!urlSelected && RawFrameTimeout > 0 && now - lastRenderTime >= RawFrameTimeout) ||
                (limitMs > 0 && currentStream.LiveFrameAgeUs >= limitMs * 1000L))
            {
                if (videoMaterial) ReleaseMaterial();
                return;
            }

            EnsureMaterial();
            if (videoMaterial)
            {
                currentStream.ApplyToMaterial(videoMaterial, stats);
                videoMaterial.SetFloat(FlipVerticalProperty, FlipVertical ? 1f : 0f);
                if (currentStream.OutputFormat == UzcvOutputFormat.RGBA)
                {
                    // The shader's RGBA path samples the transformed UV directly.
                    var scale = originalScale;
                    var offset = originalOffset;
                    if (FlipVertical)
                    {
                        scale.y = -scale.y;
                        offset.y = 1f - offset.y;
                    }
                    videoMaterial.SetTextureScale(MainTex, scale);
                    videoMaterial.SetTextureOffset(MainTex, offset);
                }
            }
        }

        private void LateUpdate()
        {
            if (IsOpen)
                ZeroCopyVideoStream.IssueRenderEvent();
        }

        private void EnsureMaterial()
        {
            if (videoMaterial || !TargetRenderer)
                return;

            var source = TargetRenderer.sharedMaterial;
            if (source && source.shader && source.shader.name == VideoShader)
            {
                videoMaterial = new Material(source);
            }
            else
            {
                var shader = Shader.Find(VideoShader);
                if (!shader)
                    return;
                videoMaterial = new Material(shader);
            }

            originalMaterial = source;
            originalScale = videoMaterial.GetTextureScale(MainTex);
            originalOffset = videoMaterial.GetTextureOffset(MainTex);
            boundRenderer = TargetRenderer;
            boundRenderer.sharedMaterial = videoMaterial;
        }

        private void ReleaseMaterial()
        {
            if (boundRenderer && videoMaterial && boundRenderer.sharedMaterial == videoMaterial)
                boundRenderer.sharedMaterial = originalMaterial;

            Destroy(videoMaterial);
            videoMaterial = null;
            originalMaterial = null;
            boundRenderer = null;
        }

        private void OnDisable() => Close();

        private void OnDestroy() => Close();
    }
}
