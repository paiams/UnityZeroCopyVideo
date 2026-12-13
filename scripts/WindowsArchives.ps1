using namespace System.IO
using namespace System.IO.Compression
using namespace System.Formats.Tar

function Get-FileList($Root) {
    [string[]] $names = Get-ChildItem -LiteralPath $Root -File -Force -Recurse | ForEach-Object {
        [Path]::GetRelativePath($Root, $_.FullName).Replace('\', '/')
    }
    [Array]::Sort($names, [StringComparer]::Ordinal)
    return $names
}

function Get-Sha256($Path) {
    (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function New-CheckedZip($Root, $Archive) {
    $names = @(Get-FileList $Root)
    $zip = [ZipFile]::Open($Archive, 'Create')
    try {
        foreach ($name in $names) {
            $entry = $zip.CreateEntry($name)
            $entry.LastWriteTime = [DateTimeOffset]::new(2000, 1, 1, 0, 0, 0, [TimeSpan]::Zero)
            $stream = $entry.Open()
            $inputFile = [File]::OpenRead("$Root/$name")
            try { $inputFile.CopyTo($stream) } finally { $inputFile.Dispose(); $stream.Dispose() }
        }
    } finally { $zip.Dispose() }

    $zip = [ZipFile]::OpenRead($Archive)
    try {
        if ($zip.Entries.Count -ne $names.Count) { throw "Incomplete zip: $Archive" }
        foreach ($entry in $zip.Entries) {
            $name = $entry.FullName
            if ($names -cnotcontains $name) { throw "Unexpected ZIP entry: $name" }
            $names = $names -cne $name
            $stream = $entry.Open()
            try {
                if ((Get-FileHash -InputStream $stream).Hash -ne (Get-Sha256 "$Root/$name")) {
                    throw "Wrong ZIP bytes: $name"
                }
            } finally { $stream.Dispose() }
        }
    } finally { $zip.Dispose() }
}

function New-UpmArchive($Root, $Archive) {
    $gzip = [GZipStream]::new([File]::Open($Archive, 'CreateNew'), [CompressionMode]::Compress)
    $writer = [TarWriter]::new($gzip, [TarEntryFormat]::Ustar, $false)
    try {
        foreach ($name in (Get-FileList $Root)) {
            $entry = [UstarTarEntry]::new([TarEntryType]::RegularFile, "package/$name")
            $entry.ModificationTime = [DateTimeOffset]::UnixEpoch
            $entry.DataStream = [File]::OpenRead("$Root/$name")
            try { $writer.WriteEntry($entry) } finally { $entry.DataStream.Dispose() }
        }
    } finally { $writer.Dispose() }
}

# Match against the trusted staging tree before using any archive path or running probes.
function Expand-CheckedUpm($Root, $Archive, $Destination) {
    $expected = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    foreach ($name in (Get-FileList $Root)) { [void]$expected.Add("package/$name") }
    $gzip = [GZipStream]::new([File]::OpenRead($Archive), [CompressionMode]::Decompress)
    $reader = [TarReader]::new($gzip)
    try {
        while ($entry = $reader.GetNextEntry()) {
            if ($entry.EntryType -ne [TarEntryType]::RegularFile -or !$expected.Remove($entry.Name)) {
                throw "Unexpected or duplicate tar entry: $($entry.Name)"
            }
            $name = $entry.Name.Substring('package/'.Length)
            if ($entry.Length -ne (Get-Item -LiteralPath "$Root/$name").Length) { throw "Wrong size: $name" }
            $out = "$Destination/$name"
            [void][Directory]::CreateDirectory([Path]::GetDirectoryName($out))
            $entry.ExtractToFile($out, $false)
            if ((Get-Sha256 $out) -ne (Get-Sha256 "$Root/$name")) { throw "Wrong tar bytes: $name" }
        }
        if ($expected.Count) { throw "Missing tar entries: $($expected -join ', ')" }
    } finally { $reader.Dispose() }
}
