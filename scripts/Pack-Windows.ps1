#Requires -Version 7.4
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $FFmpegRoot,
    [string] $D3DX12Include,
    [string] $BuildDir = "$PSScriptRoot/../build/Windows-x64",
    [switch] $RequireGpu
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
. "$PSScriptRoot/WindowsArchives.ps1"

$root = Split-Path $PSScriptRoot
$build = (New-Item -ItemType Directory -Path $BuildDir).FullName
$source = "$build/source"
$stage = "$build/package"
$docs = "$stage/Documentation~"
$ff = "$build/sdk"
$name = 'com.paiams.zerocopy-video'
$archive = "$name-win-x64.tgz"
$dx = "$docs/source"

# Copy only reviewed files, so CMake, the compiler and the loader cannot pick up other SDKs.
function Copy-VerifiedFiles($From, $To, $List) {
    foreach ($line in (Get-Content -LiteralPath $List)) {
        if ($line -cnotmatch '^([0-9a-f]{64})  ([\w./-]+)$' -or $Matches[2] -match '(^/|\.\.)') {
            throw "Invalid checksum line: $line"
        }
        $hash, $file = $Matches[1], $Matches[2]
        if ($From -ne $To) {
            [void][IO.Directory]::CreateDirectory((Split-Path "$To/$file"))
            Copy-Item -LiteralPath "$From/$file" -Destination "$To/$file"
        }
        if ((Get-Sha256 "$To/$file") -ne $hash) { throw "Unverified input: $file" }
    }
}

$inputSdk = (Resolve-Path -LiteralPath $FFmpegRoot).Path
$lock = "$PSScriptRoot/FFmpeg-Windows.sha256"
Copy-VerifiedFiles $inputSdk $ff $lock
Copy-VerifiedFiles $inputSdk $ff "$ff/headers.sha256"
if ((Get-Sha256 "$PSScriptRoot/Build-FFmpeg.sh") -ne (Get-Sha256 "$ff/source/Build-FFmpeg.sh")) {
    throw 'Rebuild and review the SDK after changing Build-FFmpeg.sh.'
}

# Compile the very same source snapshot that goes into the tarball, independent of Git or local plugins.
foreach ($file in (Get-Content -LiteralPath "$PSScriptRoot/Windows-Source.txt")) {
    if ($file -notmatch '^[\w.~/-]+$' -or $file -match '(^/|\.\.|/Plugins/.+/|\.(dll|lib|exe|pdb)$)') {
        throw "Unexpected source entry: $file"
    }
    $inputFile = Get-Item -LiteralPath "$root/$file"
    if (!$inputFile.Length -or $inputFile.LinkType) { throw "Invalid source file: $file" }
    [void][IO.Directory]::CreateDirectory((Split-Path "$source/$file"))
    if ($file -match '\.(h264|h265|mp4)$') {
        Copy-Item -LiteralPath $inputFile.FullName -Destination "$source/$file"
    } else {
        $content = [IO.File]::ReadAllText($inputFile.FullName).Replace("`r`n", "`n")
        [IO.File]::WriteAllText("$source/$file", $content)
    }
}
Copy-VerifiedFiles $source $source "$source/scripts/Notices-Windows.sha256"

[void](New-Item -ItemType Directory -Path $dx, "$docs/native")
$directX = 'https://raw.githubusercontent.com/microsoft/DirectX-Headers/f149cfead6063bcf955d1a7b1ee91a6ece90f830/include/directx/d3dx12.h'
if ($D3DX12Include) {
    Copy-Item -LiteralPath "$D3DX12Include/d3dx12.h" -Destination $dx
} else {
    Invoke-WebRequest -Uri $directX -OutFile "$dx/d3dx12.h"
}
if ((Get-Sha256 "$dx/d3dx12.h") -ne '9aebea1e2c59fe49064bbf4278ed64e9fc609430d295cabc5709236f01fa1a67') {
    throw 'Expected the Microsoft DirectX-Headers v1.606.4 single header.'
}

$cmake = (Get-Command cmake.exe -ErrorAction SilentlyContinue).Source
if (!$cmake) {
    $vswhere = "${env:ProgramFiles(x86)}/Microsoft Visual Studio/Installer/vswhere.exe"
    $cmake = & $vswhere -latest -products '*' -version '[17,18)' -find 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
}
if (!$cmake) { throw 'Install CMake and CTest, or the VS 2022 CMake tools.' }
$ctest = "$(Split-Path $cmake)/ctest.exe"
$options = '-DUZCV_BUILD_TESTS=ON', '-DUZCV_ENABLE_CUDA_D3D12=ON', '-DUZCV_ENABLE_VULKAN=OFF', '-DCMAKE_VS_GLOBALS=VcpkgEnabled=false'
& $cmake -S "$source/native" -B $build -G 'Visual Studio 17 2022' -A x64 @options `
    "-DFFMPEG_ROOT=$ff" "-DD3DX12_INCLUDE_DIR=$dx"
& $cmake --build $build --config Release --parallel 4
& $ctest --test-dir $build -C Release --no-tests=error --output-on-failure

Copy-Item -LiteralPath "$source/packages/$name/Runtime", "$source/packages/$name/Samples~" -Recurse -Destination $stage
Copy-Item -LiteralPath "$source/packages/$name/Runtime.meta", "$source/packages/$name/package.json", "$source/packages/$name/package.json.meta" -Destination $stage
$manifest = Get-Content -LiteralPath "$stage/package.json" -Raw | ConvertFrom-Json
if ($manifest.name -cne $name -or !$manifest.version -or $manifest.unity -ne '6000.0' -or
    $manifest.samples.Count -ne 1 -or $manifest.dependencies) { throw 'Unexpected UPM manifest or dependencies' }
foreach ($sample in $manifest.samples) {
    if ($sample.path -cne 'Samples~/CustomSdkAdapter' -or
        !(Test-Path -LiteralPath "$stage/$($sample.path)/CustomSdkAdapterExample.cs")) { throw "Invalid sample: $($sample.path)" }
}
$manifest.displayName = 'Zero-Copy Video (Windows x64)'
$manifest.keywords = @($manifest.keywords | Where-Object { $_ -notin 'metal', 'vulkan' }) + 'd3d11'
$manifest | Add-Member -NotePropertyName license -NotePropertyValue 'SEE LICENSE IN LICENSE.md'
$manifest | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath "$stage/package.json"
$license = [IO.File]::ReadAllText("$source/LICENSE")
[IO.File]::WriteAllText("$stage/LICENSE.md", "The MIT license covers original project code. See [third-party notices](Third%20Party%20Notices.md) for other terms, including FFmpeg and Unity headers.`n`n$license")
Copy-Item -LiteralPath "$source/LICENSE" -Destination "$docs/LICENSE.txt"
Copy-Item -LiteralPath "$source/THIRD_PARTY_NOTICES.md", "$source/ThirdPartyLicenses" -Destination $docs -Recurse
$notice = [IO.File]::ReadAllText("$docs/THIRD_PARTY_NOTICES.md")
[IO.File]::WriteAllText("$stage/Third Party Notices.md", $notice.Replace('](ThirdPartyLicenses/', '](Documentation~/ThirdPartyLicenses/'))
Copy-Item -LiteralPath "$source/docs/WINDOWS.md" -Destination "$stage/README.md"
Copy-Item -LiteralPath "$source/docs/WINDOWS.ko.md" -Destination "$docs/WINDOWS.ko.md"
$documents = @{
    'LICENSE.md' = '953a573388eb41f986129d27b6c7a1a0'
    'Third Party Notices.md' = '2a847ae2c3a3483384ca9c6048cd5447'
    'README.md' = '9006738fa1154fb08e3fdfb57837b023'
}
foreach ($file in $documents.Keys) {
    "fileFormatVersion: 2`nguid: $($documents[$file])`nTextScriptImporter:`n  externalObjects: {}" | Set-Content -LiteralPath "$stage/$file.meta"
}
Copy-Item -LiteralPath "$ff/COPYING.GPLv3", "$ff/COPYING.LGPLv3", "$ff/configuration.txt", "$ff/headers.sha256", $lock -Destination $docs
Copy-Item -LiteralPath "$source/native/include/uzcv_api.h", "$build/Release/UnityZeroCopyVideo.lib" -Destination "$docs/native"
Get-ChildItem -LiteralPath "$ff/source" -File | Copy-Item -Destination $dx
New-CheckedZip $source "$dx/UnityZeroCopyVideo.zip"

$guids = [ordered]@{
    'UnityZeroCopyVideo.dll' = '61b531bf9da3bf4458e88614a0fdcfd3'
    'avcodec-62.dll'         = '1bb32276347c60344a36a9202b873d59'
    'avformat-62.dll'        = '1adce9920f8552843a3724d1cdacbeba'
    'avutil-60.dll'          = '5d64770f834e8c04eaab59949342dddc'
    'swscale-9.dll'          = 'e4ac138046bfaed44a0791d896d8b0ae'
}
$pluginPath = 'Runtime/Plugins/x86_64'
$plugins = (New-Item -ItemType Directory -Path "$stage/$pluginPath").FullName
foreach ($file in $guids.Keys) {
    $from = if ($file -eq 'UnityZeroCopyVideo.dll') { "$build/Release" } else { "$ff/bin" }
    Copy-Item -LiteralPath "$from/$file" -Destination $plugins
    $meta = @"
fileFormatVersion: 2
guid: $($guids[$file])
PluginImporter:
  serializedVersion: 3
  platformData:
    Any:
      enabled: 0
      settings: {}
    Editor:
      enabled: 1
      settings:
        CPU: x86_64
        DefaultValueInitialized: true
        OS: Windows
    Win64:
      enabled: 1
      settings:
        CPU: x86_64
"@
    [IO.File]::WriteAllText("$plugins/$file.meta", $meta.Replace("`r`n", "`n") + "`n")
}

# Resolve dumpbin from the toolset that CMake actually selected.
$link = (Select-String -LiteralPath "$build/CMakeCache.txt" -Pattern '^CMAKE_LINKER:FILEPATH=(.+)$').Matches.Groups[1].Value
$tools = Split-Path $link
$dump = "$tools/dumpbin.exe"
$compiler = (Get-Item -LiteralPath "$tools/cl.exe").VersionInfo.FileVersion
$project = [xml](Get-Content -Raw -LiteralPath "$build/UnityZeroCopyVideo.vcxproj")
$windowsSdk = $project.Project.PropertyGroup.WindowsTargetPlatformVersion | Where-Object { $_ }
$systemDll = '^(kernel32|bcrypt|ws2_32|msvcp140|vcruntime140(_1)?|api-ms-win-crt-[a-z]+-l1-1-0)\.dll$'
$imports = [ordered]@{}
foreach ($file in $guids.Keys) {
    if (!((& $dump /nologo /headers "$plugins/$file") -match '^\s*8664 machine')) { throw "Expected AMD64: $file" }
    $dependencies = (& $dump /nologo /dependents "$plugins/$file") -match '^\s+\S+\.dll$' -replace '^\s+', ''
    if (!$dependencies) { throw "No imports detected: $file" }
    foreach ($dll in $dependencies) {
        if ($dll -notmatch $systemDll -and !$guids.Contains($dll)) { throw "Unexpected dependency: $file -> $dll" }
    }
    if ($file -eq 'UnityZeroCopyVideo.dll') {
        foreach ($library in ($guids.Keys -ne $file)) {
            if ($library -notin $dependencies) { throw "Missing dynamic import: $library" }
        }
    }
    $imports[$file] = @($dependencies)
}

$config = (Get-Content -LiteralPath "$ff/configuration.txt" -First 1) -replace '^#define FFMPEG_CONFIGURATION "(.*)"$', '$1'
$abi = "$build/tests/uzcv_c_abi_test/Release/uzcv_c_abi_test.exe"
$versions = & $abi $config
# Keep the BOM graph to shipped DLLs. Build inputs and system imports are separate evidence.
$components = foreach ($file in $guids.Keys) {
    $component = [ordered]@{
        type = 'library'
        'bom-ref' = $file
        name = $file
        version = $manifest.version
        hashes = @([ordered]@{ alg = 'SHA-256'; content = Get-Sha256 "$plugins/$file" })
        properties = @([ordered]@{ name = 'uzcv:pe-imports'; value = $imports[$file] -join ', ' })
    }
    $archiveSource = 'source/UnityZeroCopyVideo.zip'
    if ($file -ne 'UnityZeroCopyVideo.dll') {
        $versionLine = $versions -cmatch "^$([regex]::Escape($file)) "
        if ($versionLine.Count -ne 1) { throw "Missing FFmpeg version: $file" }
        $component.version = $versionLine[0].Split(' ')[1]
        $component.group = 'FFmpeg'
        $component.licenses = @(@{ license = @{ id = 'LGPL-3.0-or-later' } })
        $archiveSource = 'source/ffmpeg-8.1.4.tar.xz'
    }
    $component.externalReferences = @(
        [ordered]@{ type = 'source-distribution'; url = $archiveSource
            hashes = @([ordered]@{ alg = 'SHA-256'; content = Get-Sha256 "$docs/$archiveSource" }) }
        [ordered]@{ type = 'license'; url = 'THIRD_PARTY_NOTICES.md' }
        [ordered]@{ type = 'build-meta'; url = 'Build.txt' }
    )
    $component
}
[ordered]@{
    bomFormat = 'CycloneDX'
    specVersion = '1.6'
    version = 1
    metadata = @{ component = [ordered]@{
        type = 'library'; 'bom-ref' = $name; name = $name; version = $manifest.version
        description = 'Windows x64 native DLL inventory. Platform, driver and toolchain requirements are in Build.txt.'
    } }
    components = $components
    dependencies = @(
        [ordered]@{ ref = $name; dependsOn = @('UnityZeroCopyVideo.dll') }
        foreach ($file in $guids.Keys) {
            [ordered]@{ ref = $file; dependsOn = @($imports[$file] | Where-Object { $guids.Contains($_) }) }
        }
    )
} | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath "$docs/bom.cdx.json"
@(
    "$name $($manifest.version) | Windows x64 Release | C ABI 1"
    "Windows source snapshot: source/UnityZeroCopyVideo.zip SHA256 $(Get-Sha256 "$dx/UnityZeroCopyVideo.zip")"
    "Visual Studio 17 2022 | MSVC $compiler | Windows SDK $windowsSdk | $((& $cmake --version)[0])"
    "CMake -A x64 $options | MSVC /MD /utf-8 /d1trimfile:<native> /Brepro"
    "DirectX-Headers v1.606.4: $directX"
    "FFmpeg 8.1.4 | ffnvcodec 12.2.72.0 | llvm-mingw 20261202 UCRT | NASM 2.16.01"
    "See source/Build-FFmpeg.sh for source URLs, signature and toolchain pins."
    "See configuration.txt for the actual configure line, flags and enabled components."
    "See FFmpeg-Windows.sha256 and headers.sha256 for the development inputs."
    $versions
    "PE imports (direct dependencies of each DLL)"
    foreach ($file in $guids.Keys) { "$file -> $($imports[$file] -join ', ')" }
    "Driver and OS libraries loaded by feature: nvcuda.dll (plugin, avutil), nvcuvid.dll (avcodec),"
    "d3d11.dll, d3d12.dll, dxgi.dll and optional dxgidebug.dll (avutil)."
) | Set-Content -LiteralPath "$docs/Build.txt"
Get-FileList $stage | ForEach-Object { "$(Get-Sha256 "$stage/$_")  $_" } | Set-Content -LiteralPath "$docs/SHA256SUMS"
New-UpmArchive $stage "$build/$archive.tmp"
$verified = "$build/verified"
Expand-CheckedUpm $stage "$build/$archive.tmp" $verified

# Only the bytes read back from the finished archive are used by these probes.
$probeDir = "$build/probe"
[void](New-Item -ItemType Directory -Path $probeDir)
foreach ($file in $guids.Keys) { Copy-Item -LiteralPath "$verified/$pluginPath/$file" -Destination $probeDir }
Copy-Item -LiteralPath $abi, "$build/tests/uzcv_smoke_test/Release/uzcv_smoke_test.exe" -Destination $probeDir
$oldPath = $env:PATH
Push-Location -LiteralPath $probeDir
try {
    $env:PATH = "$env:SystemRoot\System32;$env:SystemRoot"
    & ./uzcv_c_abi_test.exe $config
    $gpuArgs = @()
    if ($RequireGpu) { $gpuArgs += '--require-gpu' }
    & ./uzcv_smoke_test.exe @gpuArgs
} finally {
    $env:PATH = $oldPath
    Pop-Location
}

# Keep the demo isolated from the developer's installed packages and graphics API preferences.
$kit = "$build/demo"
[void](New-Item -ItemType Directory -Path $kit)
Copy-Item -LiteralPath "$source/UnitySample" -Destination $kit -Recurse
Copy-Item -LiteralPath "$build/$archive.tmp" -Destination "$kit/$archive"
Copy-Item -LiteralPath "$verified/README.md", "$verified/Documentation~/LICENSE.txt" -Destination $kit
Copy-Item -LiteralPath "$verified/Documentation~/WINDOWS.ko.md" -Destination "$kit/START.ko.md"
Copy-Item -LiteralPath "$verified/Documentation~/THIRD_PARTY_NOTICES.md" -Destination $kit
Copy-Item -LiteralPath "$verified/Documentation~/ThirdPartyLicenses" -Destination $kit -Recurse
[void](New-Item -ItemType Directory -Path "$kit/UnitySample/Packages")
$demoManifest = @"
{
  "dependencies": {
    "$name": "file:../../$archive",
    "com.unity.modules.imgui": "1.0.0",
    "com.unity.modules.physics": "1.0.0",
    "com.unity.modules.imageconversion": "1.0.0"
  }
}
"@
[IO.File]::WriteAllText("$kit/UnitySample/Packages/manifest.json", $demoManifest.Replace("`r`n", "`n") + "`n")
$settings = "$kit/UnitySample/ProjectSettings/ProjectSettings.asset"
$projectText = [IO.File]::ReadAllText($settings)
$apis = '(WindowsStandaloneSupport\n    m_APIs: )[0-9a-f]+'
if ($projectText -notmatch $apis) { throw 'Cannot identify the Windows graphics API list' }
[IO.File]::WriteAllText($settings, ($projectText -replace $apis, '${1}1200000002000000'))
$kitName = 'UnityZeroCopyVideo-Windows-test.zip'
New-CheckedZip $kit "$build/$kitName.tmp"
[IO.File]::Move("$build/$archive.tmp", "$build/$archive")
[IO.File]::Move("$build/$kitName.tmp", "$build/$kitName")
$archive, $kitName | ForEach-Object { "$(Get-Sha256 "$build/$_")  $_" } | Tee-Object -FilePath "$build/SHA256SUMS"
