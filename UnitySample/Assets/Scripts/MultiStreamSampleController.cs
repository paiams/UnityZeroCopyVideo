using System;
using System.Collections.Generic;
using System.IO;
using System.Text;
using UnityEngine;

namespace UnityZeroCopyVideo.Sample
{
    public sealed class MultiStreamSampleController : MonoBehaviour
    {
        [Serializable]
        public sealed class StreamSlot
        {
            public string label;
            public ZeroCopyVideoPlayer player;
            public string streamingAssetsFile;
            public UzcvCodec codec;
            public bool useUrlInput;

            [NonSerialized] internal byte[][] accessUnits;
            [NonSerialized] internal int nextPacket;
        }

        public StreamSlot[] streams = Array.Empty<StreamSlot>();
        [Min(1)] public int targetFps = 30;

        private bool logBridgeInstalled;
        private bool started;
        private bool readyLogged;
        private double nextPacketTime;
        private GUIStyle hudLabel;

        private void OnEnable()
        {
            UzcvNative.InstallUnityLogBridge();
            logBridgeInstalled = true;
            if (started)
                RestartAllStreams();
        }

        private void Start()
        {
            started = true;
            RestartAllStreams();
        }

        private void OnDisable()
        {
            try
            {
                foreach (var slot in streams)
                    CloseSlot(slot);
            }
            finally
            {
                if (logBridgeInstalled)
                    UzcvNative.UninstallUnityLogBridge();
                logBridgeInstalled = false;
            }
        }

        [ContextMenu("Restart All Streams")]
        public void RestartAllStreams()
        {
            if (!Application.isPlaying || !isActiveAndEnabled || !logBridgeInstalled)
                return;

            readyLogged = false;
            nextPacketTime = Time.unscaledTimeAsDouble;
            foreach (var slot in streams)
            {
                if (slot?.player == null)
                {
                    Debug.LogError("[UZCV Sample] A stream slot is missing its player.", this);
                    continue;
                }

                CloseSlot(slot);
                try
                {
                    string path = Path.Combine(Application.streamingAssetsPath, slot.streamingAssetsFile);
                    slot.player.Codec = slot.codec;
                    if (slot.useUrlInput)
                    {
                        UzcvResult result = slot.player.OpenUrl(path);
                        if (result != UzcvResult.Ok)
                            throw new InvalidOperationException($"URL input returned {result}.");
                    }
                    else
                    {
                        var packets = SplitAccessUnits(File.ReadAllBytes(path), slot.codec);
                        slot.player.Open();
                        slot.accessUnits = packets;
                    }
                }
                catch (Exception exception)
                {
                    CloseSlot(slot);
                    Debug.LogError($"[UZCV Sample] Could not open {slot.label}: {exception.Message}", this);
                }
            }
        }

        private void Update()
        {
            double now = Time.unscaledTimeAsDouble;
            double interval = 1.0 / Mathf.Max(1, targetFps);
            // Limit catch-up after an editor pause so the decoder queue stays responsive.
            nextPacketTime = Math.Max(nextPacketTime, now - 3 * interval);
            while (now >= nextPacketTime)
            {
                foreach (var slot in streams)
                {
                    if (slot?.accessUnits == null || !slot.player || !slot.player.IsOpen)
                        continue;

                    byte[] packet = slot.accessUnits[slot.nextPacket];
                    UzcvResult result = slot.player.PushPacket(packet, packet.Length);
                    slot.nextPacket = (slot.nextPacket + 1) % slot.accessUnits.Length;
                    if (result != UzcvResult.Ok)
                    {
                        Debug.LogError($"[UZCV Sample] {slot.label} rejected a packet: {result}", this);
                        CloseSlot(slot);
                    }
                }
                nextPacketTime += interval;
            }

            if (readyLogged || streams.Length == 0)
                return;

            foreach (var slot in streams)
            {
                if (slot?.player == null || slot.player.LatestStats.FramesRendered == 0)
                    return;
            }

            readyLogged = true;
            Debug.Log($"[UZCV Sample] Ready: {GetTelemetrySummary()}", this);
        }

        private static void CloseSlot(StreamSlot slot)
        {
            if (slot == null)
                return;

            slot.accessUnits = null;
            slot.nextPacket = 0;
            if (slot.player && slot.player.IsOpen)
                slot.player.Close();
        }

        public string GetTelemetrySummary()
        {
            var summary = new StringBuilder();
            summary.Append($"{SystemInfo.graphicsDeviceType} | {SystemInfo.graphicsDeviceName}");
            foreach (var slot in streams)
            {
                if (slot?.player == null)
                    continue;

                UzcvStreamStats stats = slot.player.LatestStats;
                string colorSpace = stats.Width == 0 ? "Pending" : stats.ColorSpace switch
                {
                    0 => "BT.709",
                    1 => "BT.601",
                    2 => "BT.2020",
                    _ => stats.ColorSpace.ToString()
                };
                summary.AppendLine();
                summary.AppendLine($"{slot.label} | {slot.codec} / {slot.player.OutputFormat} | {stats.Width} x {stats.Height}");
                summary.AppendLine($"Backend {stats.ActiveBackend} | Zero-copy {(stats.ZeroCopyActive != 0 ? "on" : "off")} | {colorSpace}");
                summary.Append($"Decoded {stats.FramesDecoded} | Rendered {stats.FramesRendered} | Dropped {stats.FramesDropped}");
            }
            return summary.ToString();
        }

        private void OnGUI()
        {
            hudLabel ??= new GUIStyle(GUI.skin.label) { wordWrap = true };
            float width = Mathf.Max(1, Mathf.Min(460, Screen.width - 24));
            GUILayout.BeginArea(new Rect(12, 12, width, Screen.height));
            GUILayout.BeginVertical(GUI.skin.box);
            GUILayout.Label(GetTelemetrySummary(), hudLabel);
            GUILayout.EndVertical();
            GUILayout.EndArea();
        }

        internal static byte[][] SplitAccessUnits(byte[] data, UzcvCodec codec)
        {
            bool hevc = codec == UzcvCodec.HEVC;
            if (!hevc && codec != UzcvCodec.H264)
                throw new ArgumentException("Specify H.264 or HEVC for an Annex-B clip.", nameof(codec));

            int nalStart = FindStartCode(data, 0, out int header);
            if (nalStart < 0)
                throw new InvalidDataException("The clip contains no Annex-B start code.");

            var packets = new List<byte[]>();
            int packetStart = nalStart;
            bool hasPicture = false;
            while (nalStart < data.Length)
            {
                int nextStart = FindStartCode(data, header, out int nextHeader);
                int nalEnd = nextStart < 0 ? data.Length : nextStart;
                int payload = header + (hevc ? 2 : 1);
                if (payload >= nalEnd)
                    throw new InvalidDataException("The clip contains a truncated NAL unit.");

                int type = hevc ? (data[header] >> 1) & 0x3f : data[header] & 0x1f;
                bool slice = hevc ? type <= 31 : type is 1 or 2 or 5;
                bool prefix = hevc ? (type is >= 32 and <= 35 or 39) : (type is >= 6 and <= 9);
                // shortcut: H.264 uses progressive sample clips with first_mb_in_slice=0 at picture start. Use a full picture-header parser for arbitrary inputs.
                bool firstSlice = slice && (data[payload] & 0x80) != 0;
                if (hasPicture && (prefix || firstSlice))
                {
                    packets.Add(data.AsSpan(packetStart, nalStart - packetStart).ToArray());
                    packetStart = nalStart;
                    hasPicture = false;
                }

                hasPicture |= slice;
                nalStart = nalEnd;
                header = nextHeader;
            }

            if (hasPicture)
                packets.Add(data.AsSpan(packetStart).ToArray());
            if (packets.Count == 0)
                throw new InvalidDataException("The clip contains no coded pictures.");
            return packets.ToArray();
        }

        private static int FindStartCode(byte[] data, int start, out int header)
        {
            for (int i = start; i < data.Length - 2; i++)
            {
                if (data[i] != 0 || data[i + 1] != 0)
                    continue;

                if (data[i + 2] == 1)
                {
                    header = i + 3;
                    return i;
                }

                if (data[i + 2] == 0 && i < data.Length - 3 && data[i + 3] == 1)
                {
                    header = i + 4;
                    return i;
                }
            }

            header = data.Length;
            return -1;
        }
    }
}
