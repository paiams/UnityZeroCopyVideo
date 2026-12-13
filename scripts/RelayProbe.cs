// Standalone test scene add-on. Only synthetic publications on IPv4 loopback.
using System;
using System.Collections;
using System.IO;
using UnityEngine;
using UnityZeroCopyVideo;
using UnityZeroCopyVideo.Sample;
using Clock = System.Diagnostics.Stopwatch;

public sealed class RelayProbe : MonoBehaviour
{
    [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.AfterSceneLoad)]
    static void Begin()
    {
        FindFirstObjectByType<MultiStreamSampleController>().enabled = false;
        Application.logMessageReceived += (_, _, type) =>
        {
            if (type == LogType.Exception || type == LogType.Error) Application.Quit(1);
        };
        new GameObject("Loopback probe").AddComponent<RelayProbe>();
    }

    // Read the same white guard, ten bits and black guard as Test-Realtime.ps1.
    static int ReadMarker(Texture2D row, Transform quad)
    {
        int id = 0;
        for (int k = 0; k < 12; ++k)
        {
            var point = quad.TransformPoint(new Vector3((k + 0.5f) / 12 - 0.5f, 0, 0));
            int x = (int)Camera.main.WorldToScreenPoint(point).x;
            float v = row.GetPixel(x, 0).r;
            if ((v > 0.2f && v < 0.8f) || (k == 0 && v < 0.8f) || (k == 11 && v > 0.2f))
                throw new Exception($"Invalid marker on {quad.name} at bit {k} x={x} value={v}");
            if (k > 0 && k < 11 && v > 0.5f) id |= 1 << (k - 1);
        }
        if (id >= 600) throw new Exception($"Invalid marker {id}");
        return id;
    }

    IEnumerator Start()
    {
        Application.runInBackground = true;
        QualitySettings.vSyncCount = 0;
        Application.targetFrameRate = 120;
        var args = Environment.GetCommandLineArgs();
        var scene = FindFirstObjectByType<MultiStreamSampleController>();
        var players = Array.ConvertAll(scene.streams, x => x.player);
        var end = new WaitForEndOfFrame();
        yield return end;
        int port = int.Parse(args[Array.IndexOf(args, "-relay-port") + 1]);
        var originals = Array.ConvertAll(players, x => x.TargetRenderer.sharedMaterial);
        var counts = new ulong[4];
        var last = new long[4];
        var gaps = new long[4];
        var epochs = new int[4];
        var row = new Texture2D(Screen.width, 1, TextureFormat.RGBA32, false);
        int y = (int)Camera.main.WorldToScreenPoint(players[0].transform.position).y;
        UzcvNative.InstallUnityLogBridge();
        Debug.Log("CLOCK " + DateTime.UtcNow.ToString("o"));
        var clock = Clock.StartNew();
        for (int i = 0; i < 4; i++)
        {
            var p = players[i];
            p.Codec = UzcvCodec.H264;
            p.PreferredBackend = UzcvBackend.Auto;
            p.OutputFormat = UzcvOutputFormat.NV12;
            p.EnableZeroCopy = true;
            if (p.OpenUrl($"rtsp://127.0.0.1:{port}/ch{i}") != UzcvResult.Ok)
                throw new Exception("URL rejected");
        }
        long next = 1000;
        using (var csv = new StreamWriter("relay.csv"))
        {
            csv.AutoFlush = true;
            csv.WriteLine("ms,channel,session,packets,skipped,decoded,submitted,dropped,queued,zero_copy,marker,max_gap_ms");
            while (true)
            {
                yield return end;
                long now = clock.ElapsedMilliseconds;
                bool sample = now >= next;
                if (sample)
                {
                    var camera = Camera.main;
                    var saved = RenderTexture.active;
                    var previous = camera.targetTexture;
                    var target = RenderTexture.GetTemporary(Screen.width, Screen.height, 24);
                    try
                    {
                        camera.targetTexture = target;
                        camera.Render();
                        RenderTexture.active = target;
                        row.ReadPixels(new Rect(0, y, Screen.width, 1), 0, 0, false);
                    }
                    finally
                    {
                        camera.targetTexture = previous;
                        RenderTexture.active = saved;
                        RenderTexture.ReleaseTemporary(target);
                    }
                    next += 1000;
                }
                for (int i = 0; i < 4; ++i)
                {
                    var p = players[i];
                    var s = p.LatestStats;
                    if (sample && (s.FramesRendered < 5 || now - last[i] > 300))
                        Debug.Log($"NOT_READY ch={i} ms={now} packet={s.PacketsReceived} rejected={s.PacketsDropped} decoded={s.FramesDecoded} submitted={s.FramesRendered} queue={s.QueuedFrames} width={s.Width}");
                    if (s.FramesRendered == 0)
                    {
                        if (p.TargetRenderer.sharedMaterial != originals[i]) throw new Exception("Old material still bound");
                        if (counts[i] != 0) Debug.Log($"CLEAR ch={i} session={epochs[i]} ms={now}");
                        counts[i] = 0;
                        continue;
                    }
                    if (s.ActiveBackend != UzcvBackend.CUDA || s.ZeroCopyActive != 1 ||
                        s.Width != 1920 || s.Height != 1080 || s.QueuedFrames > 3 || s.FramesRendered < counts[i])
                        throw new Exception($"Invalid output on channel {i} ms={now} session={epochs[i]} " +
                            $"backend={s.ActiveBackend} zeroCopy={s.ZeroCopyActive} resolution={s.Width}x{s.Height} " +
                            $"submitted={s.FramesRendered} prior={counts[i]} decoded={s.FramesDecoded} " +
                            $"dropped={s.FramesDropped} received={s.PacketsReceived} skipped={s.PacketsDropped} queued={s.QueuedFrames}");
                    if (counts[i] == 0)
                    {
                        ++epochs[i];
                        gaps[i] = 0;
                        Debug.Log($"ACTIVE ch={i} session={epochs[i]} ms={now}");
                    }
                    else gaps[i] = Math.Max(gaps[i], now - last[i]);
                    if (s.FramesRendered != counts[i]) last[i] = now;
                    counts[i] = s.FramesRendered;
                    if (!sample || counts[i] < 5) continue;
                    int id = ReadMarker(row, p.transform);
                    csv.WriteLine($"{now},{i},{epochs[i]},{s.PacketsReceived},{s.PacketsDropped},{s.FramesDecoded},{counts[i]},{s.FramesDropped},{s.QueuedFrames},{s.ZeroCopyActive},{id},{gaps[i]}");
                    gaps[i] = 0;
                }
                if (sample && File.Exists("finish")) break;
            }
        }
        foreach (var p in players) p.Close();
        UzcvNative.UninstallUnityLogBridge();
        Destroy(row);
        Debug.Log("RELAY_COMPLETE");
        Application.Quit(0);
    }
}
