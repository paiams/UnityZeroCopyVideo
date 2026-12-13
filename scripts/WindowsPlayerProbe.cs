// Added only to an extracted copy of the Windows test kit.
using System;
using System.Collections;
using System.IO;
using UnityEngine;
using UnityEngine.Rendering;
using UnityZeroCopyVideo;
using UnityZeroCopyVideo.Sample;
#if UNITY_EDITOR
using UnityEditor;
using UnityEditor.Build;
using UnityEditor.Build.Reporting;

public sealed class WindowsImporterCheck : IPreprocessBuildWithReport
{
    public int callbackOrder => 0;

    public void OnPreprocessBuild(BuildReport report)
    {
        int count = 0;
        foreach (var plugin in PluginImporter.GetAllImporters())
        {
            if (!plugin.assetPath.StartsWith("Packages/com.paiams.zerocopy-video/Runtime/Plugins/x86_64/", StringComparison.Ordinal))
                continue;
            if (plugin.GetCompatibleWithAnyPlatform() || !plugin.GetCompatibleWithEditor() ||
                plugin.GetEditorData("OS") != "Windows" || plugin.GetEditorData("CPU") != "x86_64" ||
                !plugin.GetCompatibleWithPlatform(BuildTarget.StandaloneWindows64) ||
                plugin.GetPlatformData(BuildTarget.StandaloneWindows64, "CPU") != "x86_64" ||
                plugin.GetCompatibleWithPlatform(BuildTarget.StandaloneWindows) ||
                plugin.GetCompatibleWithPlatform(BuildTarget.StandaloneLinux64) ||
                plugin.GetCompatibleWithPlatform(BuildTarget.StandaloneOSX) || plugin.GetCompatibleWithPlatform(BuildTarget.Android))
                throw new BuildFailedException("Incorrect plugin platforms for " + plugin.assetPath);
            Debug.Log($"UZCV_IMPORT {Path.GetFileName(plugin.assetPath)} {AssetDatabase.AssetPathToGUID(plugin.assetPath)}");
            count++;
        }
        if (count != 5) throw new BuildFailedException($"Expected five native DLLs, got {count}");
    }
}
#endif

public sealed class WindowsPlayerProbe : MonoBehaviour
{
    [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.AfterSceneLoad)]
    static void Begin()
    {
        var probe = new GameObject("Package test");
        if (Array.IndexOf(Environment.GetCommandLineArgs(), "-uzcv-live") >= 0)
        {
            FindFirstObjectByType<MultiStreamSampleController>().enabled = false;
            probe.AddComponent<RealtimeProbe>();
        }
        else probe.AddComponent<WindowsPlayerProbe>();
    }

    IEnumerator Start()
    {
        Application.logMessageReceived += (_, _, type) =>
        {
            if (type == LogType.Exception || type == LogType.Error) Application.Quit(1);
        };
        Application.runInBackground = true;
        Application.targetFrameRate = 60;
        var controller = FindFirstObjectByType<MultiStreamSampleController>();
        if (!controller || controller.streams.Length != 4) throw new Exception("Expected the four-stream scene");
        Camera.main.aspect = (float)Width / Height;
        bool d3d12 = SystemInfo.graphicsDeviceType == GraphicsDeviceType.Direct3D12;
        string[] args = Environment.GetCommandLineArgs();
        int url = Array.IndexOf(args, "-uzcv-url");
        if (url >= 0)
        {
            yield return CheckReconnect(controller, args[url + 1], int.Parse(args[url + 2]), d3d12);
            yield break;
        }
        for (int round = 0; round < 3; round++)
        {
            if (round > 0)
            {
                controller.RestartAllStreams();
                foreach (var slot in controller.streams)
                    if (slot.player.LatestStats.FramesRendered != 0) throw new Exception("Stale restart stats");
            }
            yield return new WaitForSecondsRealtime(1.5f);
            var before = Capture(round, 0);
            var counts = Array.ConvertAll(controller.streams, s => s.player.LatestStats.FramesRendered);
            yield return new WaitForSecondsRealtime(1f);
            var after = Capture(round, 1);
            Debug.Log($"UZCV_ROUND {round} {controller.GetTelemetrySummary()}");
            for (int i = 0; i < controller.streams.Length; i++)
            {
                var slot = controller.streams[i];
                var stats = slot.player.LatestStats;
                bool nv12 = i != 2;
                if ((slot.player.LiveFrameAgeUs >= 0) != (i < 3))
                    throw new Exception("Missing live age or finite input marked live on " + slot.label);
                if (!slot.player.IsOpen || stats.Width != 256 || stats.Height != 256 ||
                    stats.FramesDecoded == 0 || counts[i] == 0 || stats.FramesRendered <= counts[i] ||
                    stats.ActiveBackend != UzcvBackend.CUDA || stats.ZeroCopyActive != (d3d12 && nv12 ? 1 : 0) ||
                    slot.player.OutputFormat != (nv12 ? UzcvOutputFormat.NV12 : UzcvOutputFormat.RGBA))
                    throw new Exception("Unexpected playback state for " + slot.label);

                // Read the rendered quads, including the shader and UV plane, after two different frames.
                Vector3 center = Camera.main.WorldToViewportPoint(slot.player.transform.position);
                int cx = (int)(center.x * Width), cy = (int)(center.y * Height);
                int moving = 0, colored = 0;
                Vector3 stripe = Vector3.zero;
                for (int y = cy - 40; y < cy + 40; y++)
                    for (int x = cx - 40; x < cx + 40; x++)
                    {
                        int p = y * Width + x;
                        var a = before[p];
                        var b = after[p];
                        if (Math.Abs(b.r - b.g) + Math.Abs(b.g - b.b) > 60) colored++;
                        if (Math.Abs(a.r - b.r) + Math.Abs(a.g - b.g) + Math.Abs(a.b - b.b) > 30) moving++;
                        if (x >= cx + 20 && x < cx + 30) stripe += new Vector3(b.r, b.g, b.b);
                    }
                // The same strip is magenta, green, cyan and mixed horizontal bars in the four clips.
                stripe /= 800;
                var marker = new[] { Color.magenta, Color.green, Color.cyan, Color.gray }[i];
                Debug.Log($"UZCV_PIXELS {round} {slot.label} colored={colored} changed={moving} stripe={stripe}");
                if (colored < 500 || moving < 50) throw new Exception("Blank or frozen output for " + slot.label);
                if (Vector3.Distance(stripe, new Vector3(marker.r, marker.g, marker.b) * 255) > 145)
                    throw new Exception("Wrong channel colors for " + slot.label);
            }
        }
        // Replace a running URL with the same dimensions. Its old texture must not flash during the new probe.
        var file = controller.streams[3];
        var previous = file.player.TargetRenderer.sharedMaterial;
        var path = Path.Combine(Application.streamingAssetsPath, file.streamingAssetsFile);
        if (file.player.OpenUrl(path) != UzcvResult.Ok || file.player.LatestStats.FramesRendered != 0 ||
            file.player.TargetRenderer.sharedMaterial == previous)
            throw new Exception("URL replacement kept the previous presentation");
        yield return new WaitForSecondsRealtime(1);
        if (file.player.LatestStats.FramesRendered == 0) throw new Exception("URL did not resume");
        previous = file.player.TargetRenderer.sharedMaterial;
        file.player.CloseUrl();
        if (file.player.LatestStats.Width != 0 || file.player.TargetRenderer.sharedMaterial == previous)
            throw new Exception("Closed URL kept its material");

        var raw = controller.streams[0];
        var units = raw.accessUnits;
        raw.accessUnits = null;
        previous = raw.player.TargetRenderer.sharedMaterial;
        yield return new WaitForSecondsRealtime(2.3f);
        var hidden = raw.player.TargetRenderer.sharedMaterial;
        if (!hidden || hidden == previous) throw new Exception("Stalled raw input remained visible");
        ulong frozenAt = raw.player.LatestStats.FramesRendered;
        raw.accessUnits = units;
        yield return new WaitForSecondsRealtime(0.6f);
        if (raw.player.LatestStats.FramesRendered <= frozenAt || raw.player.TargetRenderer.sharedMaterial == hidden)
            throw new Exception("Stalled raw input did not resume");
        // Let a packet age between render events. Even a newly decoded frame can be stale.
        raw.player.RawFrameTimeout = 0;
        raw.player.MaxLiveFrameAgeMs = 250;
        raw.accessUnits = null;
        yield return new WaitForSecondsRealtime(0.1f);
        yield return new WaitForEndOfFrame();
        Capture(-1, 0); // Complete all prior render events before supplying the test packet.
        frozenAt = raw.player.LatestStats.FramesRendered;
        ulong oldDrops = raw.player.LatestStats.FramesDropped;
        var packet = units[raw.nextPacket];
        raw.nextPacket = (raw.nextPacket + 1) % units.Length;
        if (raw.player.PushPacket(packet, packet.Length) != UzcvResult.Ok)
            throw new Exception("Raw test packet rejected");
        System.Threading.Thread.Sleep(400);
        yield return new WaitForEndOfFrame();
        yield return new WaitForEndOfFrame();
        yield return new WaitForEndOfFrame();
        if (raw.player.LatestStats.FramesRendered != frozenAt || raw.player.LatestStats.FramesDropped <= oldDrops ||
            raw.player.LiveFrameAgeUs < 350000 ||
            raw.player.TargetRenderer.sharedMaterial != hidden)
            throw new Exception("Old raw frame not hidden by its packet age");
        raw.accessUnits = units;
        yield return new WaitForSecondsRealtime(0.6f);
        if (raw.player.LiveFrameAgeUs < 0 || raw.player.LiveFrameAgeUs >= 250000 ||
            raw.player.TargetRenderer.sharedMaterial == hidden)
            throw new Exception("Fresh frame not restored");
        raw.player.Close();
        if (raw.player.LiveFrameAgeUs != -1) throw new Exception("Stale age after close");
        Debug.Log("UZCV_AGE live, finite, hide and restore passed");
        Debug.Log("UZCV_RECOVERY URL replacement, close, raw stall and resume passed");
        Debug.Log("UZCV_PASS " + SystemInfo.graphicsDeviceType);
        Application.Quit(0);
    }

    const int Width = 640, Height = 360;

    static IEnumerator CheckReconnect(MultiStreamSampleController scene, string url, int cycles, bool d3d12)
    {
        yield return new WaitForSecondsRealtime(1);
        var player = scene.streams[3].player;
        player.MaxLiveFrameAgeMs = 500;
        if (player.OpenUrl(url) != UzcvResult.Ok) throw new Exception("Live URL rejected");
        var hidden = player.TargetRenderer.sharedMaterial;
        var counts = new ulong[3];
        var changed = new double[3];
        double longest = 0;
        void CheckPeers()
        {
            for (int i = 0; i < counts.Length; ++i)
            {
                var stats = scene.streams[i].player.LatestStats;
                double now = Time.unscaledTimeAsDouble;
                if (counts[i] != 0) longest = Math.Max(longest, now - changed[i]);
                if (stats.FramesRendered == 0 || longest > 1) throw new Exception($"Neighbour {i} stalled");
                if (counts[i] == stats.FramesRendered) continue;
                counts[i] = stats.FramesRendered;
                changed[i] = now;
            }
        }
        Debug.Log("URL_READY");
        for (int cycle = 0; cycle <= cycles; cycle++)
        {
            bool red = cycle % 2 == 0;
            int width = red ? 256 : 320;
            double start = Time.unscaledTimeAsDouble;
            double nextReport = 4;
            while (player.LatestStats.Width != width || player.LatestStats.FramesRendered < 10)
            {
                CheckPeers();
                if (Time.unscaledTimeAsDouble - start > 25) throw new Exception("No video after reconnect");
                if (Time.unscaledTimeAsDouble - start >= nextReport)
                {
                    var state = player.LatestStats;
                    Debug.Log($"URL_WAIT {cycle} width={state.Width} backend={state.ActiveBackend} received={state.PacketsReceived} skipped={state.PacketsDropped} decoded={state.FramesDecoded} submitted={state.FramesRendered}");
                    nextReport += 4;
                }
                yield return null;
            }
            var s = player.LatestStats;
            if (player.LiveFrameAgeUs < 0)
                throw new Exception("No live frame age after reconnect");
            if (s.ActiveBackend != UzcvBackend.CUDA || s.ZeroCopyActive != (d3d12 ? 1 : 0))
                throw new Exception("Unexpected reconnect backend");
            var center = Camera.main.WorldToViewportPoint(player.transform.position);
            var pixel = Capture(-1, 0)[(int)(center.y * Height) * Width + (int)(center.x * Width)];
            if ((red ? pixel.r - pixel.b : pixel.b - pixel.r) < 140) throw new Exception("Old or invalid URL pixels");
            Debug.Log($"URL_PIXELS {cycle} width={width} red={pixel.r} blue={pixel.b} submitted={s.FramesRendered} skipped={s.PacketsDropped} zero_copy={s.ZeroCopyActive}");
            if (cycle == cycles) break;
            start = Time.unscaledTimeAsDouble;
            while (player.LatestStats.Width != 0)
            {
                CheckPeers();
                if (Time.unscaledTimeAsDouble - start > 7) throw new Exception("Stale video after disconnection");
                yield return null;
            }
            if (player.TargetRenderer.sharedMaterial != hidden) throw new Exception("Old material still visible");
            Debug.Log($"URL_RESET {cycle} cleared");
        }
        player.CloseUrl();
        Debug.Log(FormattableString.Invariant($"URL_COMPLETE neighbour_max_gap_ms={longest * 1000:F1}"));
        Application.Quit(0);
    }

    static Color32[] Capture(int round, int frame)
    {
        var camera = Camera.main;
        var target = RenderTexture.GetTemporary(Width, Height, 24);
        var previous = RenderTexture.active;
        var pixels = new Texture2D(Width, Height, TextureFormat.RGBA32, false);
        try
        {
            camera.targetTexture = target;
            camera.Render();
            RenderTexture.active = target;
            pixels.ReadPixels(new Rect(0, 0, Width, Height), 0, 0, false);
            if (round >= 0) File.WriteAllBytes($"{SystemInfo.graphicsDeviceType}-{round}-{frame}.png", pixels.EncodeToPNG());
            return pixels.GetPixels32();
        }
        finally
        {
            camera.targetTexture = null;
            RenderTexture.active = previous;
            RenderTexture.ReleaseTemporary(target);
            Destroy(pixels);
        }
    }
}
