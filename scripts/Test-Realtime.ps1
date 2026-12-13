#Requires -Version 7.4
param(
    [Parameter(Mandatory)] [string] $BuildDir,
    [Parameter(Mandatory)] [string] $OutDir,
    [ValidateSet(11, 12)] [int] $Api = 12,
    [ValidateRange(2, 86400)] [int] $Seconds = 60,
    [ValidateRange(0, 10000)] [int] $Restarts = 0,
    [ValidateRange(0, 2000)] [int] $StallMs = 0,
    [ValidateRange(0, 90)] [int] $BurstFrames = 0,
    [ValidateRange(30, 240)] [int] $RenderFps = 120,
    [ValidateSet(1, 3)] [int] $QueueDepth = 3,
    [string] $TestDir = "$BuildDir/player-test",
    [string] $Clip = "$BuildDir/clock.h264",
    [string] $FFmpeg = 'ffmpeg'
)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
if ($BurstFrames -and ($StallMs -or $Seconds -lt 6)) { throw 'Use at least 6 seconds with a burst and no render stall.' }
$build = (Resolve-Path -LiteralPath $BuildDir).Path
$player = (Resolve-Path -LiteralPath "$TestDir/Player").Path
$out = (New-Item -ItemType Directory -Path $OutDir).FullName
foreach ($dll in (Get-ChildItem -LiteralPath "$build/verified/Runtime/Plugins/x86_64" -Filter *.dll)) {
    if ((Get-FileHash -LiteralPath $dll.FullName).Hash -ne
        (Get-FileHash -LiteralPath "$player/Probe_Data/Plugins/x86_64/$($dll.Name)").Hash) {
        throw "Player DLL differs from package: $($dll.Name)"
    }
}
if (!(Test-Path -LiteralPath $Clip)) {
    # White guard, ten bits of absolute frame number, black guard. No B frames.
    $filter = 'drawbox=0:448:1920:184:black:t=fill,drawbox=0:448:160:184:white:t=fill'
    foreach ($i in 0..9) { $filter += ",drawbox=$((1+$i)*160):448:160:184:white:t=fill:enable='bitand(n,$(1 -shl $i))'" }
    & $FFmpeg -nostdin -v error -n -f lavfi -i testsrc2=size=1920x1080:rate=60 -vf $filter -frames:v 600 -c:v libx264 -pix_fmt yuv420p -preset ultrafast -tune zerolatency -threads 1 -g 60 -keyint_min 60 -sc_threshold 0 -bf 0 -colorspace bt709 -f h264 $Clip
}
$clipPath = (Resolve-Path -LiteralPath $Clip).Path
$log = "$out/Player.log"
$arguments = "-force-d3d$Api -screen-fullscreen 0 -screen-width 1280 -screen-height 720 -logFile `"$log`" -uzcv-live `"$clipPath`" $Seconds $Restarts $StallMs $RenderFps $BurstFrames $QueueDepth"
@("api=$Api seconds=$Seconds restarts=$Restarts stall_ms=$StallMs render_fps=$RenderFps burst_frames=$BurstFrames queue_depth=$QueueDepth",
  "clip_sha256=$((Get-FileHash -LiteralPath $clipPath).Hash)",
  "plugin_sha256=$((Get-FileHash -LiteralPath "$player/Probe_Data/Plugins/x86_64/UnityZeroCopyVideo.dll").Hash)") | Set-Content "$out/run.txt"
"utc,seconds,private_bytes,working_set,handles,threads,cpu_s,dedicated_bytes,shared_bytes,adapter_dedicated_bytes" | Set-Content "$out/memory.csv"
$p = Start-Process -FilePath "$player/Probe.exe" -ArgumentList $arguments -WorkingDirectory $out -WindowStyle Hidden -PassThru
$clock = [Diagnostics.Stopwatch]::StartNew()
try {
    while (!$p.WaitForExit(2000)) {
        if ($clock.Elapsed.TotalSeconds -gt 90 + ($Restarts+1)*($Seconds+8)) { throw "Player timed out. See $log" }
        if ($clock.Elapsed.TotalSeconds -gt 90 -and
            (!(Test-Path -LiteralPath "$out/frames.csv") -or (Get-Item -LiteralPath "$out/frames.csv").LastWriteTimeUtc -lt [datetime]::UtcNow.AddSeconds(-90))) {
            throw "Player stopped reporting. See $log"
        }
        $p.Refresh()
        if ($p.HasExited) { break }
        $row = "$([datetime]::UtcNow.ToString('o')),$([int]$clock.Elapsed.TotalSeconds),$($p.PrivateMemorySize64),$($p.WorkingSet64),$($p.HandleCount),$($p.Threads.Count),$($p.TotalProcessorTime.TotalSeconds)"
        $gpu = Get-CimInstance -ClassName Win32_PerfFormattedData_GPUPerformanceCounters_GPUProcessMemory -Filter "Name LIKE 'pid[_]$($p.Id)[_]%'" -ErrorAction SilentlyContinue
        if ($gpu) {
            $row += ",$(($gpu | Measure-Object DedicatedUsage -Sum).Sum),$(($gpu | Measure-Object SharedUsage -Sum).Sum)"
        } else { $row += ',,' }
        # Process counters can overstate allocations across device teardown. Also record adapter usage.
        $adapters = Get-CimInstance -ClassName Win32_PerfFormattedData_GPUPerformanceCounters_GPUAdapterMemory -ErrorAction SilentlyContinue
        $total = ($adapters | Measure-Object DedicatedUsage -Sum).Sum
        Add-Content -LiteralPath "$out/memory.csv" -Value "$row,$total"
    }
    if ($p.ExitCode -ne 0 -or !(Select-String -LiteralPath $log -SimpleMatch "LIVE_COMPLETE Direct3D$Api")) {
        throw "Player failed with exit $($p.ExitCode). See $log"
    }
} finally {
    if (!$p.HasExited) { $p.Kill() }
    $p.Dispose()
}
$end = Get-Content "$out/frames.csv" -Tail 4
if (($end -match "^$Restarts,drain,").Count -ne 4) { throw 'Missing final samples' }
$end
