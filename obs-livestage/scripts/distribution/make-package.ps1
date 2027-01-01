#requires -version 5.1
# Run after the native plugin and the single-file reader have been built.
[CmdletBinding()]
param(
    [string]$BuildDir,
    [string]$OutputDir
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

function Assert-LocalPath([string]$Path) {
    $current = [IO.Path]::GetFullPath($Path)
    if ($current -notmatch '^[a-z]:\\') { throw "Use a local drive: $current" }
    while ($current) {
        try {
            if ([IO.File]::GetAttributes($current) -band [IO.FileAttributes]::ReparsePoint) {
                throw "Refusing reparse point: $current"
            }
        } catch [IO.FileNotFoundException] {
        } catch [IO.DirectoryNotFoundException] {
        }
        $current = [IO.Path]::GetDirectoryName($current)
    }
}

function Add-Entry([IO.Compression.ZipArchive]$Archive, [string]$Name, [byte[]]$Content) {
    $entry = $Archive.CreateEntry($Name, [IO.Compression.CompressionLevel]::Optimal)
    $entry.LastWriteTime = [DateTimeOffset]::new(2000, 1, 1, 0, 0, 0, [TimeSpan]::Zero)
    $stream = $entry.Open()
    try { $stream.Write($Content, 0, $Content.Length) } finally { $stream.Dispose() }
}

$repo = [IO.Path]::GetFullPath("$PSScriptRoot\..\..")
if (!$BuildDir) { $BuildDir = "$repo\build_livestage_020" }
if (!$OutputDir) { $OutputDir = "$repo\dist" }
$BuildDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($BuildDir)
$OutputDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDir)
Assert-LocalPath "$repo\buildspec.json"
Assert-LocalPath "$PSScriptRoot\install.ps1"
Assert-LocalPath $OutputDir
$spec = [IO.File]::ReadAllText("$repo\buildspec.json") | ConvertFrom-Json
$version = $spec.version
if ($spec.name -ne 'obs-livestage' -or $version -notmatch '^\d+\.\d+\.\d+$') { throw 'Invalid buildspec.' }
$filename = "obs-livestage-$version-windows-x64.zip"
$zip = [IO.Path]::Combine($OutputDir, $filename)
foreach ($path in $zip, "$zip.sha256") {
    Assert-LocalPath $path
    if ([IO.File]::Exists($path) -or [IO.Directory]::Exists($path)) { throw "Already exists: $path" }
}

$names = @(& "$PSScriptRoot\install.ps1" -ListPayload) + 'install.ps1' + 'INSTALL.md'
$inputs = [ordered]@{}
foreach ($name in $names) {
    $source = switch ($name) {
        'payload/obs-livestage.dll' { "$BuildDir\RelWithDebInfo\obs-livestage.dll" }
        'payload/data/reader/LivestageReader.exe' { "$BuildDir\reader\LivestageReader.exe" }
        'install.ps1' { "$PSScriptRoot\install.ps1" }
        'INSTALL.md' { "$PSScriptRoot\INSTALL.md" }
        default { [IO.Path]::Combine($repo, ($name -replace '^payload/', '')) }
    }
    Assert-LocalPath $source
    if (![IO.File]::Exists($source)) { throw "Missing: $source" }
    if ($name -match '\.(dll|exe)$') {
        $info = [Diagnostics.FileVersionInfo]::GetVersionInfo($source)
        $fileVersion = "$($info.FileMajorPart).$($info.FileMinorPart).$($info.FileBuildPart)"
        # A .NET build may append a source revision as SemVer build metadata.
        $productVersion = '^' + [regex]::Escape($version) + '(?:\+[0-9a-z.-]+)?$'
        if ($fileVersion -ne $version -or $info.ProductVersion -notmatch $productVersion) {
            throw "Expected $version, got $fileVersion ($($info.ProductVersion)): $source"
        }
        $reader = [IO.BinaryReader]::new([IO.File]::OpenRead($source))
        try {
            if ($reader.ReadUInt16() -ne 0x5a4d) { throw "Invalid binary: $source" }
            $reader.BaseStream.Position = 60
            $reader.BaseStream.Position = $reader.ReadUInt32()
            if ($reader.ReadUInt32() -ne 0x4550 -or $reader.ReadUInt16() -ne 0x8664) {
                throw "Windows x64 required: $source"
            }
        } finally { $reader.Dispose() }
    }
    $inputs[$name] = $source
}

[void][IO.Directory]::CreateDirectory($OutputDir)
$temp = "$zip.$([guid]::NewGuid().ToString('N')).tmp"
$manifest = [ordered]@{ version = $version; sha256 = [ordered]@{} }
$sha = [Security.Cryptography.SHA256]::Create()
try {
    $archive = [IO.Compression.ZipFile]::Open($temp, [IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($name in $inputs.Keys) {
            $content = [IO.File]::ReadAllBytes($inputs[$name])
            if (!$content.Length) { throw "Empty: $name" }
            # The SDK apphost carries Microsoft's own build-server symbol path.
            # Reject absolute references to our own projects' debug symbols.
            if ($name -match '\.(dll|exe)$' -and [Text.Encoding]::ASCII.GetString($content) -match '(?i)[A-Z]:[\\/][ -~]{0,512}(?:obs-livestage|LivestageReader)\.pdb\x00') {
                throw "Build path embedded in $name. Rebuild with a filename-only PDB reference."
            }
            $manifest.sha256[$name] = [BitConverter]::ToString($sha.ComputeHash($content)).Replace('-','')
            Add-Entry $archive $name $content
        }
        $json = $manifest | ConvertTo-Json -Depth 4
        Add-Entry $archive 'manifest.json' ([Text.Encoding]::UTF8.GetBytes($json))
    } finally { $archive.Dispose() }

    $digest = (Get-FileHash -LiteralPath $temp -Algorithm SHA256).Hash.ToLowerInvariant()
    [IO.File]::WriteAllText("$temp.sha256", "$digest  $filename" + [Environment]::NewLine, [Text.Encoding]::ASCII)
    [IO.File]::Move($temp, $zip)
    [IO.File]::Move("$temp.sha256", "$zip.sha256")
    Write-Host "Created: $zip"
    Write-Host "SHA-256: $digest"
} finally {
    $sha.Dispose()
    foreach ($path in $temp, "$temp.sha256") {
        if ([IO.File]::Exists($path)) { [IO.File]::Delete($path) }
    }
}
