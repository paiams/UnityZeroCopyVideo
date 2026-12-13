#Requires -Version 7.4
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $BuildDir,
    [string] $UnityEditor,
    [string] $TestDir = "$BuildDir/player-test"
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/WindowsArchives.ps1"
$build = (Resolve-Path -LiteralPath $BuildDir).Path
$test = (New-Item -ItemType Directory -Path $TestDir).FullName
$archive = 'com.paiams.zerocopy-video-win-x64.tgz'
$kit = 'UnityZeroCopyVideo-Windows-test.zip'
$hashes = Get-Content -LiteralPath "$build/SHA256SUMS"
foreach ($file in $kit, $archive) {
    if ($hashes -cnotcontains "$(Get-Sha256 "$build/$file")  $file") { throw "Changed artifact: $file" }
}
[IO.Compression.ZipFile]::ExtractToDirectory("$build/$kit", $test)
if ((Get-Sha256 "$test/$archive") -ne (Get-Sha256 "$build/$archive")) { throw 'Different UPM in demo' }
Expand-CheckedUpm "$build/verified" "$test/$archive" "$test/package"
$project = "$test/UnitySample"
$player = "$test/Player"
if (!$UnityEditor) {
    $version = (Get-Content -LiteralPath "$project/ProjectSettings/ProjectVersion.txt" -First 1).Split(' ')[1]
    $UnityEditor = "$env:ProgramFiles/Unity/Hub/Editor/$version/Editor/Unity.exe"
}
$plugins = "$test/package/Runtime/Plugins/x86_64"
Copy-Item -LiteralPath "$PSScriptRoot/WindowsPlayerProbe.cs", "$PSScriptRoot/RealtimeProbe.cs", "$test/package/Samples~/CustomSdkAdapter/CustomSdkAdapterExample.cs" -Destination "$project/Assets"

function Invoke-UnityTest($Exe, $Arguments, $Log, $Seconds) {
    $process = Start-Process -FilePath $Exe -ArgumentList "$Arguments -logFile `"$Log`"" `
        -WorkingDirectory $test -WindowStyle Hidden -PassThru
    if ($Exe -eq "$player/Probe.exe") {
        $deadline = [DateTime]::UtcNow.AddSeconds(40)
        do {
            if ($process.WaitForExit(500)) { break }
            $modules = Get-Process -Id $process.Id -Module
        } until ('nvcuvid.dll' -in $modules.ModuleName -or [DateTime]::UtcNow -ge $deadline)
    }
    if (!$process.WaitForExit($Seconds * 1000)) {
        $process.Kill($true)
        throw "Timed out after $Seconds seconds. See $Log"
    }
    if ($process.ExitCode -ne 0) { throw "Exit $($process.ExitCode). See $Log" }
    if ($Exe -eq "$player/Probe.exe") {
        $loaded = $modules | Where-Object { $_.ModuleName -in $dlls.Name }
        if ('nvcuvid.dll' -notin $modules.ModuleName -or 'nvcuda.dll' -notin $modules.ModuleName -or
            !$loaded -or (Compare-Object $dlls.FullName $loaded.FileName)) { throw "Unexpected runtime modules. See $Log" }
        $modules | Where-Object { $_.ModuleName -in $dlls.Name -or $_.ModuleName -in 'nvcuvid.dll', 'nvcuda.dll' } |
            ForEach-Object FileName | Set-Content -LiteralPath "$Log.modules.txt"
    }
}

$editorLog = "$test/Editor.log"
Invoke-UnityTest $UnityEditor "-batchmode -quit -projectPath `"$project`" -buildWindows64Player `"$player/Probe.exe`"" $editorLog 900
if (Select-String -LiteralPath $editorLog -Pattern 'Asset Packages/com\.paiams\.zerocopy-video/.*has no meta file') {
    throw "The Editor ignored package files. See $editorLog"
}
$playerPlugins = "$player/Probe_Data/Plugins/x86_64"
$dlls = Get-ChildItem -LiteralPath $playerPlugins -Filter *.dll -File
if ($dlls.Count -ne 5) { throw "Unexpected Player DLL set: $($dlls.Name)" }
foreach ($file in $dlls) {
    $guid = (Select-String -LiteralPath "$plugins/$($file.Name).meta" -Pattern '^guid: (\w+)$').Matches.Groups[1].Value
    if (!$guid -or !(Select-String -LiteralPath $editorLog -SimpleMatch "UZCV_IMPORT $($file.Name) $guid") -or
        (Get-Sha256 $file.FullName) -ne (Get-Sha256 "$plugins/$($file.Name)")) {
        throw "Importer or Player DLL mismatch: $($file.Name)"
    }
}
Copy-Item -LiteralPath "$test/package/Documentation~" -Destination $player -Recurse
$oldPath = $env:PATH
try {
    $env:PATH = "$env:SystemRoot\System32;$env:SystemRoot"
    foreach ($api in 11, 12) {
        $log = "$test/D3D$api.log"
        # Player batch mode disables the normal render-thread job configuration.
        Invoke-UnityTest "$player/Probe.exe" "-force-d3d$api -screen-fullscreen 0 -screen-width 640 -screen-height 360" $log 60
        $lines = Get-Content -LiteralPath $log
        if ("UZCV_PASS Direct3D$api" -cnotin $lines -or @($lines -match '^UZCV_PIXELS ').Count -ne 12 -or
            @($lines -match '^UZCV_RECOVERY ').Count -ne 1 -or
            @($lines -match '^UZCV_AGE ').Count -ne 1 -or
            $lines -match 'Exception:|DllNotFound|EntryPointNotFound|Shader error|Could not open|rejected a packet') {
            throw "Unity Player validation failed. See $log"
        }
        $lines -match '^(UZCV_|Backend |Decoded |    (Renderer|Driver):)'
    }
} finally { $env:PATH = $oldPath }
