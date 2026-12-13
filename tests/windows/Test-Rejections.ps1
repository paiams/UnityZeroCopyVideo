#Requires -Version 7.4
# Only run this on a trusted local build. The ABI check executes the built probe.
param([Parameter(Mandatory)] [string] $BuildDir)
$ErrorActionPreference = 'Stop'
$b=(Resolve-Path -LiteralPath $BuildDir).Path
$work=(New-Item -ItemType Directory -Path "$b/rejection-tests-$([guid]::NewGuid().ToString('N').Substring(0,8))").FullName
. "$b/source/scripts/WindowsArchives.ps1"
Copy-Item -LiteralPath "$b/source","$b/sdk" -Destination $work -Recurse
$src="$work/source"
$ff="$work/sdk"
$dx="$b/verified/Documentation~/source"
$cases=@(
  'sdk/include/libavcodec/avcodec.h','sdk/include/libavutil/avconfig.h',
  'sdk/include/ffnvcodec/dynlink_cuda.h','sdk/headers.sha256','sdk/lib/avformat.lib',
  'sdk/bin/avcodec-62.dll','sdk/COPYING.GPLv3','sdk/COPYING.LGPLv3',
  'sdk/source/nv-codec-headers.tar.gz','sdk/source/ffmpeg-8.1.4.tar.xz',
  'sdk/source/ffmpeg-8.1.4.tar.xz.asc','sdk/source/ffmpeg-devel.asc',
  'sdk/source/Build-FFmpeg.sh','sdk/configuration.txt','source/scripts/Build-FFmpeg.sh',
  'source/native/src/Unity/IUnityGraphicsD3D11.h','source/ThirdPartyLicenses/Unity-NativeRenderingPlugin.txt',
  'source/ThirdPartyLicenses/MinGW-CRT.txt','source/ThirdPartyLicenses/FFmpeg-components.txt',
  'source/THIRD_PARTY_NOTICES.md','source/LICENSE','source/UnitySample/Assets/StreamingAssets/sample_video.mp4'
)
$index=0
foreach($file in $cases){
    $index++
    $path="$work/$file"
    $data=[IO.File]::ReadAllBytes($path)
    $data[4]=$data[4] -bxor 1
    [IO.File]::WriteAllBytes($path,$data)
    $out="$work/bad-$index"
    $reason=''
    try {
        & "$src/scripts/Pack-Windows.ps1" -FFmpegRoot $ff -D3DX12Include $dx -BuildDir $out | Out-Null
    } catch {
        $reason=$_.Exception.Message
    } finally {
        Copy-Item -LiteralPath "$b/$file" -Destination $path -Force
    }
    if($reason -notmatch 'Unverified input|Rebuild and review' -or (Test-Path -LiteralPath "$out/CMakeCache.txt")) {
        throw "Unexpected result: $file ($reason)"
    }
    "Reject: $file -> $reason"
}
[IO.File]::WriteAllText("$work/d3dx12.h","// wrong header")
$blocked=$false
try { & "$src/scripts/Pack-Windows.ps1" -FFmpegRoot $ff -D3DX12Include $work -BuildDir "$work/bad-dx" | Out-Null }
catch { $blocked=$_.Exception.Message -like '*Expected the Microsoft DirectX-Headers*' }
if(!$blocked){throw 'accepted unpinned DirectX header'}
'Reject: unpinned d3dx12.h'
$blocked=$false
try { & "$src/scripts/Pack-Windows.ps1" -FFmpegRoot $ff -D3DX12Include $dx -BuildDir "$work/bad-dx" | Out-Null }
catch { $blocked=$_.CategoryInfo.Category -eq 'ResourceExists' -or $_.Exception -is [IO.IOException] }
if(!$blocked){throw 'accepted stale build directory'}
'Reject: stale directory'
$PSNativeCommandUseErrorActionPreference=$false
$info=& "$b/probe/uzcv_c_abi_test.exe" '--invalid-configuration' 2>&1
if ($LASTEXITCODE -ne 1 -or !($info -match 'strcmp\(configuration')) {throw 'expected FFmpeg configuration rejection'}
'Reject: mismatched runtime configuration'

$trusted=New-Item -ItemType Directory "$work/trusted"
[IO.File]::WriteAllText("$trusted/native.dll","abcd")
[IO.File]::WriteAllText("$trusted/notice.md","MIT")
$foreign=New-Item -ItemType Directory "$work/different"
[IO.File]::WriteAllText("$foreign/native.dll","abcd")
foreach ($variant in 'missing','mutated','additional','duplicate','traversal','link') {
    $badTar="$work/$variant.tgz"
    switch ($variant) {
      missing {New-UpmArchive $foreign.FullName $badTar}
      mutated {[IO.File]::WriteAllText("$foreign/notice.md","xxx");New-UpmArchive $foreign.FullName $badTar}
      additional {[IO.File]::WriteAllText("$foreign/notice.md","MIT");[IO.File]::WriteAllText("$foreign/unexpected.dll","bad");New-UpmArchive $foreign.FullName $badTar}
      default {
          $gzip=[IO.Compression.GzipStream]::new([IO.File]::Open($badTar,'CreateNew'),[IO.Compression.CompressionMode]::Compress)
          $writer=[System.Formats.Tar.TarWriter]::new($gzip,[System.Formats.Tar.TarEntryFormat]::Ustar,$false)
          try {
              $writer.WriteEntry("$trusted/native.dll",'package/native.dll')
              if($variant -eq 'link'){
                 $entry=[System.Formats.Tar.UstarTarEntry]::new('SymbolicLink','package/notice.md')
                 $entry.LinkName='../other.md'; $writer.WriteEntry($entry)
              }else{
                 $entryName=if($variant -eq 'traversal'){'package/../outside.dll'}else{'package/native.dll'}
                 $writer.WriteEntry("$trusted/native.dll",$entryName)
              }
          }finally { $writer.Dispose() }
      }
    }
    $err=''
    try {Expand-CheckedUpm $trusted.FullName $badTar "$work/extracted-$variant"}
    catch {$err=$_.Exception.Message}
    if ($err -notmatch 'Unexpected or duplicate tar|Missing tar entries|Wrong tar bytes' -or (Test-Path "$work/outside.dll")) {throw "Unexpected $variant result: $err"}
    "Reject: $variant -> $err"
}
'All package rejection checks passed'
