// Test-only component added to an extracted copy of the package demo.
using System;
using System.Collections;
using System.IO;
using System.Threading;
using UnityEngine;
using UnityEngine.Rendering;
using UnityZeroCopyVideo;
using UnityZeroCopyVideo.Sample;
using Clock = System.Diagnostics.Stopwatch;

public sealed class RealtimeProbe : MonoBehaviour
{
    const int Channels = 4, Rate = 60, Period = 600;
    readonly long[] sent = new long[Channels * Period];
    readonly int[] sequence = new int[Channels * Period];
    readonly int[] phase = new int[Channels];
    ZeroCopyVideoPlayer[] players;
    byte[][] packets;
    Texture2D row;
    Thread producer;
    volatile bool stop;
    volatile int pushed;
    volatile Exception failure;
    long slowestPush;
    long epoch;
    int frames;
    int burst;
    long released;

    static double Ms(long ticks) => ticks * 1000.0 / Clock.Frequency;

    void Feed()
    {
        try
        {
            for (int n = 0; !stop && n < frames; n++)
            {
                long due = epoch + n * Clock.Frequency / Rate;
                bool buffer = burst != 0 && n == frames / 2 - burst;
                long release = buffer ? epoch + (frames / 2) * Clock.Frequency / Rate : due;
                while (Clock.GetTimestamp() < release && !stop)
                {
                    if (Ms(release - Clock.GetTimestamp()) > 1.5) Thread.Sleep(1);
                    else Thread.SpinWait(32);
                }
                if (stop) return;
                if (buffer) Volatile.Write(ref released, Clock.GetTimestamp());
                long late = Clock.GetTimestamp() - due;
                if (late > Volatile.Read(ref slowestPush)) Interlocked.Exchange(ref slowestPush, late);
                for (int i = 0; i < Channels; i++)
                {
                    int id = (phase[i] + n) % Period;
                    byte[] packet = packets[id];
                    sequence[i * Period + id] = n;
                    Volatile.Write(ref sent[i * Period + id], Clock.GetTimestamp());
                    if (players[i].PushPacket(packet, packet.Length, n * 1000000L / Rate) != UzcvResult.Ok)
                        throw new Exception($"Rejected packet {n} on channel {i}");
                }
                pushed = n + 1;
            }
        }
        catch (Exception e) { failure = e; }
    }

    // The middle band carries a white guard, 10 bits of frame ID and a black guard.
    int ReadId(int channel)
    {
        var quad = players[channel].transform;
        int id = 0;
        for (int k = 0; k < 12; k++)
        {
            var point = quad.TransformPoint(new Vector3((k + 0.5f) / 12 - 0.5f, 0, 0));
            int x = (int)Camera.main.WorldToScreenPoint(point).x;
            float value = row.GetPixel(x, 0).r;
            if ((value > 0.2f && value < 0.8f) || (k == 0 && value < 0.8f) || (k == 11 && value > 0.2f))
                return -1;
            if (k > 0 && k < 11 && value > 0.5f) id |= 1 << (k - 1);
        }
        if (id >= Period) throw new Exception($"Invalid frame ID {id}");
        return id;
    }

    void Capture(int y)
    {
        var camera = Camera.main;
        var target = RenderTexture.GetTemporary(Screen.width, Screen.height, 24);
        var previous = RenderTexture.active;
        var previousTarget = camera.targetTexture;
        try
        {
            camera.targetTexture = target;
            camera.Render();
            RenderTexture.active = target;
            row.ReadPixels(new Rect(0, y, Screen.width, 1), 0, 0, false);
        }
        finally
        {
            camera.targetTexture = previousTarget;
            RenderTexture.active = previous;
            RenderTexture.ReleaseTemporary(target);
        }
    }

    IEnumerator Start()
    {
        Application.logMessageReceived += (_, _, type) =>
        {
            if (type == LogType.Exception || type == LogType.Error) Application.Quit(1);
        };
        var args = Environment.GetCommandLineArgs();
        int p = Array.IndexOf(args, "-uzcv-live");
        packets = MultiStreamSampleController.SplitAccessUnits(File.ReadAllBytes(args[p + 1]), UzcvCodec.H264);
        if (packets.Length != Period) throw new Exception($"Expected {Period} access units, got {packets.Length}");
        frames = checked(int.Parse(args[p + 2]) * Rate);
        int restarts = int.Parse(args[p + 3]), stall = int.Parse(args[p + 4]);
        Application.runInBackground = true;
        QualitySettings.vSyncCount = 0;
        Application.targetFrameRate = int.Parse(args[p + 5]);
        burst = int.Parse(args[p + 6]);
        int depth = int.Parse(args[p + 7]);
        var scene = FindFirstObjectByType<MultiStreamSampleController>();
        players = Array.ConvertAll(scene.streams, s => s.player);
        if (players.Length != Channels) throw new Exception("Expected four players");
        bool d3d12 = SystemInfo.graphicsDeviceType == GraphicsDeviceType.Direct3D12;
        Debug.Log($"LIVE_BEGIN {SystemInfo.graphicsDeviceType} {SystemInfo.graphicsDeviceName} input={Rate} target={Application.targetFrameRate}");
        var endFrame = new WaitForEndOfFrame();
        yield return endFrame;
        row = new Texture2D(Screen.width, 1, TextureFormat.RGBA32, false);
        int y = (int)Camera.main.WorldToScreenPoint(players[0].transform.position).y;
        using (var csv = new StreamWriter("frames.csv"))
        {
            csv.AutoFlush = true;
            csv.WriteLine("round,event,channel,ms,unity_frame,pushed,accepted,decoded,rendered,dropped,packet_drops,queued,zero_copy,marker,age_ms,first_ms,max_gap_ms,feed_late_ms,source_age_ms");
            for (int round = 0; round <= restarts; round++)
            {
                long restartAt = Clock.GetTimestamp();
                foreach (var player in players) player.Close();
                long closed = Clock.GetTimestamp();
                Array.Clear(sent, 0, sent.Length);
                for (int i = 0; i < Channels; i++)
                {
                    var player = players[i];
                    if (player.LatestStats.FramesRendered != 0) throw new Exception("Stale restart statistics");
                    player.Codec = UzcvCodec.H264;
                    player.SourceUrl = null;
                    player.OutputFormat = UzcvOutputFormat.NV12;
                    player.PreferredBackend = UzcvBackend.Auto;
                    player.EnableZeroCopy = true;
                    player.MaxQueuedFrames = depth;
                    player.Open();
                    phase[i] = (120 * i + 60 * round) % Period;
                }
                var first = new double[Channels];
                var last = new long[Channels];
                var gap = new double[Channels];
                var counts = new ulong[Channels];
                var ids = new int[Channels];
                var previous = new int[Channels];
                var previousMs = new double[Channels];
                bool stalled = false;
                bool caughtUp = false;
                released = 0;
                int nextSample = 0, startFrame = Time.frameCount;
                pushed = 0;
                slowestPush = 0;
                epoch = Clock.GetTimestamp();
                Debug.Log(FormattableString.Invariant($"LIVE_OPEN round={round} close_ms={Ms(closed - restartAt):F2} open_ms={Ms(epoch - closed):F2}"));
                producer = new Thread(Feed) { IsBackground = true };
                producer.Start();
                for (;;)
                {
                    yield return endFrame;
                    if (failure != null) throw failure;
                    long now = Clock.GetTimestamp();
                    double elapsed = Ms(now - epoch);
                    bool ready = true;
                    for (int i = 0; i < Channels; i++)
                    {
                        var s = players[i].LatestStats;
                        if (s.FramesRendered > counts[i])
                        {
                            if (counts[i] == 0) first[i] = Ms(now - restartAt);
                            else gap[i] = Math.Max(gap[i], Ms(now - last[i]));
                            last[i] = now;
                            counts[i] = s.FramesRendered;
                        }
                        if (counts[i] == 0) ready = false;
                        else if (s.Width != 1920 || s.Height != 1080 || s.ActiveBackend != UzcvBackend.CUDA ||
                            s.ZeroCopyActive != (d3d12 ? 1 : 0) || s.QueuedFrames > depth ||
                            (pushed < frames && Ms(now - last[i]) > 2000 + stall))
                            throw new Exception($"Invalid playback state on channel {i}, round {round}, frame {counts[i]}");
                    }
                    if (elapsed > frames * 1000.0 / Rate + 5000 || (!ready && elapsed > 5000))
                        throw new Exception("Live playback timed out");
                    bool drain = pushed == frames && round == restarts;
                    bool final = pushed == frames && (!drain || elapsed >= frames * 1000.0 / Rate + 200);
                    long resumed = Volatile.Read(ref released);
                    bool recovering = resumed != 0 && !caughtUp;
                    if (ready && (final || recovering || (!drain && elapsed >= nextSample)))
                    {
                        Capture(y);
                        long sampled = Clock.GetTimestamp();
                        for (int i = 0; i < Channels; i++) ids[i] = ReadId(i);
                        if (Array.IndexOf(ids, -1) >= 0)
                        {
                            if (nextSample != 0 || elapsed > 1000) throw new Exception("Invalid frame marker");
                            continue; // The first render submission can precede the first visible texture.
                        }
                        double lateMs = Ms(Interlocked.Exchange(ref slowestPush, 0));
                        if (nextSample == 0)
                            Debug.Log(FormattableString.Invariant($"LIVE_VISIBLE round={round} first_pixels_ms={Ms(sampled - restartAt):F2}"));
                        string kind = final ? (drain ? "drain" : "cut") : recovering ? "burst" : nextSample == 0 ? "start" : "sample";
                        double oldest = 0;
                        for (int i = 0; i < Channels; i++)
                        {
                            var s = players[i].LatestStats;
                            int id = ids[i];
                            long stamp = Volatile.Read(ref sent[i * Period + id]);
                            if (stamp == 0 || stamp > sampled) throw new Exception($"Wrong channel or stale ID {id} on {i}, round {round}");
                            double age = Ms(sampled - stamp);
                            int number = sequence[i * Period + id];
                            double sourceAge = Ms(sampled - epoch) - number * 1000.0 / Rate;
                            if (number < previous[i] || (burst == 0 && nextSample > 0 && !final &&
                                Ms(sampled - epoch) - previousMs[i] > 500 && number == previous[i]))
                                throw new Exception($"Reversed or repeated picture on {i}, round {round}");
                            if (burst == 0 && (s.PacketsDropped > 0 || sourceAge > 1000 + stall))
                                throw new Exception($"Input loss or stale output on {i}, round {round}");
                            previous[i] = number;
                            previousMs[i] = Ms(sampled - epoch);
                            oldest = Math.Max(oldest, sourceAge);
                            csv.WriteLine(FormattableString.Invariant($"{round},{kind},{i},{Ms(sampled - epoch):F3},{Time.frameCount - startFrame},{pushed},{s.PacketsReceived},{s.FramesDecoded},{s.FramesRendered},{s.FramesDropped},{s.PacketsDropped},{s.QueuedFrames},{s.ZeroCopyActive},{id},{age:F3},{first[i]:F3},{gap[i]:F3},{lateMs:F3},{sourceAge:F3}"));
                            if (final && drain && (id != (phase[i] + frames - 1) % Period ||
                                s.PacketsReceived != (ulong)frames || s.FramesDecoded != s.FramesRendered + s.FramesDropped ||
                                (burst == 0 && s.FramesDecoded != (ulong)frames) || s.QueuedFrames != 0))
                                throw new Exception($"Final frame or accounting mismatch on {i}, ID {id}");
                            gap[i] = 0;
                        }
                        if (recovering && oldest < 50)
                        {
                            Debug.Log(FormattableString.Invariant($"LIVE_CAUGHT_UP round={round} recovery_ms={Ms(sampled - resumed):F2}"));
                            caughtUp = true;
                        }
                        if (final)
                        {
                            if (burst > 0 && !caughtUp) throw new Exception("Buffered input did not recover");
                            break;
                        }
                        if (elapsed >= nextSample) nextSample += 1000;
                    }
                    if (stall > 0 && !stalled && pushed >= frames / 2)
                    {
                        stalled = true;
                        Thread.Sleep(stall);
                        nextSample = (int)elapsed;
                    }
                }
                producer.Join();
                producer = null;
            }
        }
        Shutdown();
        Debug.Log("LIVE_COMPLETE " + SystemInfo.graphicsDeviceType);
        Application.Quit(0);
    }

    void Shutdown()
    {
        stop = true;
        producer?.Join();
        if (players != null)
            foreach (var player in players) if (player) player.Close();
        players = null;
    }

    void OnDestroy()
    {
        Shutdown();
        if (row) Destroy(row);
    }
}
