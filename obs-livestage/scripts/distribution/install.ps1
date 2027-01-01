#requires -version 5.1
# Extract the verified release into an empty directory. Start with -WhatIf.
[CmdletBinding(SupportsShouldProcess, DefaultParameterSetName='Install')]
param(
    [Parameter(ParameterSetName='Install')]
    [Parameter(ParameterSetName='Restore', Mandatory)]
    [string]$ObsRoot,
    [Parameter(ParameterSetName='Restore', Mandatory)]
    [ValidatePattern('^[a-fA-F0-9]{32}$')][string]$Rollback,
    [Parameter(ParameterSetName='Files', Mandatory)][switch]$ListPayload
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# Shared by the packer and installer. No path from JSON is used for I/O.
$files = @(
    'LICENSE'
    'THIRD-PARTY-NOTICES.txt'
    'payload/obs-livestage.dll'
    'payload/data/reader/LivestageReader.exe'
    'payload/data/bridge/asr-bridge.mjs'
    'payload/data/bridge/danmaku-bridge.mjs'
    'payload/data/locale/en-US.ini'
    'payload/data/locale/zh-CN.ini'
    'payload/data/sdk.js'
    'payload/data/templates/blc-compat/blc-compat.js'
    'payload/data/templates/blc-compat/index.html'
    'payload/data/templates/danmaku-list/index.html'
    'payload/data/templates/live-desk/index.html'
    'payload/data/templates/start/index.html'
    'payload/data/templates/subtitle-bar/index.html'
)
if ($ListPayload) { return $files }

function Assert-PlainPath([string]$Path) {
    # Check every existing component, including junctions and dangling symlinks.
    if ($Path -notmatch '^[A-Za-z]:[\\/]' -or $Path.Substring(2).Contains(':')) {
        throw "Use a local drive path: $Path"
    }
    $full = [IO.Path]::GetFullPath($Path)
    $parent = [IO.Path]::GetPathRoot($full)
    foreach ($piece in $full.Substring($parent.Length).Split('\')) {
        if (!$piece) { continue }
        $parent = [IO.Path]::Combine($parent, $piece)
        try { $attr = [IO.File]::GetAttributes($parent) }
        catch [IO.FileNotFoundException] { break }
        catch [IO.DirectoryNotFoundException] { break }
        if ($attr -band [IO.FileAttributes]::ReparsePoint) { throw "Refusing reparse point: $parent" }
        if ($parent -ne $full -and !($attr -band [IO.FileAttributes]::Directory)) {
            throw "Expected directory: $parent"
        }
    }
}

function Get-FileDigest([string]$Path) {
    Assert-PlainPath $Path
    if ([IO.Directory]::Exists($Path)) { throw "Expected a file: $Path" }
    if (![IO.File]::Exists($Path)) { return '-' }
    $stream = [IO.File]::OpenRead($Path)
    try {
        $digest = [Security.Cryptography.SHA256]::Create()
        try { return [BitConverter]::ToString($digest.ComputeHash($stream)).Replace('-', '') }
        finally { $digest.Dispose() }
    } finally { $stream.Dispose() }
}

function Assert-X64([string]$Path) {
    $reader = [IO.BinaryReader]::new([IO.File]::OpenRead($Path))
    try {
        if ($reader.ReadUInt16() -ne 0x5a4d) { throw "Invalid binary: $Path" }
        $reader.BaseStream.Position = 60
        $reader.BaseStream.Position = $reader.ReadUInt32()
        if ($reader.ReadUInt32() -ne 0x4550 -or $reader.ReadUInt16() -ne 0x8664) {
            throw "Windows x64 required: $Path"
        }
    } finally { $reader.Dispose() }
}

function Get-RegistryValue([string]$Key, [string]$Name) {
    $item = Get-Item -LiteralPath $Key -ErrorAction SilentlyContinue
    if ($item) { return $item.GetValue($Name) }
}

function Find-ObsRoots {
    $steam = @(
        "$env:ProgramFiles\Steam"
        "$([Environment]::GetEnvironmentVariable('ProgramFiles(x86)'))\Steam"
        Get-RegistryValue 'HKCU:\Software\Valve\Steam' 'SteamPath'
    )
    $roots = @("$env:ProgramFiles\obs-studio", "$env:LOCALAPPDATA\Programs\obs-studio")
    foreach ($key in 'HKLM:\SOFTWARE', 'HKLM:\SOFTWARE\WOW6432Node', 'HKCU:\SOFTWARE') {
        $steam += Get-RegistryValue "$key\Valve\Steam" 'InstallPath'
        $roots += Get-RegistryValue "$key\OBS Studio" ''
        foreach ($app in 'OBS Studio','Steam App 1905180') {
            $roots += Get-RegistryValue "$key\Microsoft\Windows\CurrentVersion\Uninstall\$app" 'InstallLocation'
        }
    }
    $libraries = @($steam | Where-Object { $_ -match '^[A-Za-z]:[\\/]' } | Sort-Object -Unique)
    foreach ($location in $libraries) {
        $vdf = "$location\steamapps\libraryfolders.vdf"
        if ([IO.File]::Exists($vdf)) {
            Assert-PlainPath $vdf
            foreach ($line in [IO.File]::ReadLines($vdf)) {
                if ($line -match '^\s*"(?:path|\d+)"\s+"([A-Za-z]:[\\/][^"]*)"') {
                    $libraries += $Matches[1].Replace('\\','\')
                }
            }
        }
    }
    foreach ($library in $libraries) {
        $roots += "$library\steamapps\common\OBS Studio"
    }
    foreach ($root in $roots) {
        if ($root -match '^[A-Za-z]:[\\/]' -and [IO.File]::Exists("$root\bin\64bit\obs64.exe")) {
            [IO.Path]::GetFullPath($root).TrimEnd('\')
        }
    }
}

function Assert-Dependencies {
    # Read version resources and runtime files. Never execute a discovered program.
    $node = Get-Command -Name node.exe -CommandType Application -ErrorAction SilentlyContinue |
        Select-Object -First 1 -ExpandProperty Source
    if (!$node) {
        $node = @("$env:ProgramFiles\nodejs\node.exe", "$env:LOCALAPPDATA\Programs\nodejs\node.exe",
            "$env:APPDATA\nvm\node.exe", "$env:USERPROFILE\scoop\shims\node.exe", "$env:LOCALAPPDATA\Volta\bin\node.exe") |
            Where-Object { [IO.File]::Exists($_) } | Select-Object -First 1
    }
    $missing = @()
    if (!$node -or (Get-Item -LiteralPath $node).VersionInfo.FileMajorPart -lt 22) {
        $missing += 'Node.js 22+ (node.exe on PATH)'
    } else { Write-Host "Node.js: $node" }

    $dotnet = Get-RegistryValue 'HKLM:\SOFTWARE\dotnet\Setup\InstalledVersions\x64' 'InstallLocation'
    foreach ($base in @($dotnet, "$env:ProgramFiles\dotnet")) {
        if (!$base -or ![IO.File]::Exists("$base\dotnet.exe")) { continue }
        $desktop = "$base\shared\Microsoft.WindowsDesktop.App"
        if (![IO.Directory]::Exists($desktop)) { continue }
        foreach ($dir in [IO.Directory]::GetDirectories($desktop, '8.0.*')) {
            $ver = [IO.Path]::GetFileName($dir)
            if ($ver -match '^8\.0\.\d+$' -and [IO.File]::Exists("$dir\PresentationFramework.dll") -and
                [IO.File]::Exists("$base\shared\Microsoft.NETCore.App\$ver\coreclr.dll")) {
                Assert-X64 "$base\dotnet.exe"
                Assert-X64 "$base\shared\Microsoft.NETCore.App\$ver\coreclr.dll"
                Write-Host ".NET Desktop x64: $dir"
                if ($missing.Count) { throw "Missing: $missing" }
                return
            }
        }
    }
    $missing += '.NET Desktop Runtime 8 x64'
    throw "Missing: $($missing -join ', ')"
}

function Assert-Stopped {
    $running = @(Get-Process -Name obs64, obs32, LivestageReader -ErrorAction SilentlyContinue)
    if ($running.Count) { throw "Exit OBS and LivestageReader first. Running: $($running.ProcessName -join ', ')" }
}

function Get-TargetMap([bool]$SecondLayout) {
    $map = [ordered]@{}
    foreach ($name in $files) {
        if ($name -eq 'payload/obs-livestage.dll') {
            $map['obs-plugins/64bit/obs-livestage.dll'] = $name
            if ($SecondLayout) { $map['plugins/obs-livestage/obs-livestage.dll'] = $name }
        } else {
            $entry = $name -replace '^payload/data/',''
            $map["data/obs-plugins/obs-livestage/$entry"] = $name
            if ($SecondLayout) { $map["plugins/obs-livestage/data/$entry"] = $name }
        }
    }
    return $map
}

function Set-CheckedFile([string]$Target, [string]$Before, [string]$After, [string]$Source) {
    if ((Get-FileDigest $Target) -ne $Before) { throw "File changed: $Target" }
    if ($After -eq '-') {
        [IO.File]::Delete($Target)
    } else {
        if ((Get-FileDigest $Source) -ne $After) { throw "Invalid source: $Source" }
        $dir = [IO.Path]::GetDirectoryName($Target)
        [void][IO.Directory]::CreateDirectory($dir)
        $temp = [IO.Path]::Combine($dir, [IO.Path]::GetRandomFileName())
        [IO.File]::Copy($Source, $temp, $false)
        try {
            if ((Get-FileDigest $temp) -ne $After -or (Get-FileDigest $Target) -ne $Before) {
                throw "File changed during copy: $Target"
            }
            if ($Before -eq '-') { [IO.File]::Move($temp, $Target) }
            else { [IO.File]::Replace($temp, $Target, [System.Management.Automation.Language.NullString]::Value) }
        } finally {
            if ([IO.File]::Exists($temp)) { [IO.File]::Delete($temp) }
        }
    }
    if ((Get-FileDigest $Target) -ne $After) { throw "Verification failed: $Target" }
}

if (![Environment]::Is64BitProcess -or [Environment]::OSVersion.Platform -ne 'Win32NT') {
    throw 'Run 64-bit PowerShell on Windows.'
}
$manifestPath = "$PSScriptRoot\manifest.json"
Assert-PlainPath $manifestPath
$manifest = [IO.File]::ReadAllText($manifestPath) | ConvertFrom-Json
if ($manifest.version -notmatch '^\d+\.\d+\.\d+$') { throw 'Invalid version.' }
$hashes = @{}
foreach ($name in ($files + 'install.ps1' + 'INSTALL.md')) {
    $hash = $manifest.sha256.$name
    if ($hash -notmatch '^[0-9a-f]{64}$' -or (Get-FileDigest "$PSScriptRoot\$name") -ne $hash) {
        throw "Package verification failed: $name"
    }
    $hashes[$name] = $hash
}
Write-Host "Livestage $($manifest.version) - package verified."

if (!$ObsRoot) {
    $found = @(Find-ObsRoots | Sort-Object -Unique)
    if ($found.Count -ne 1) {
        foreach ($candidate in $found) { Write-Host "  $candidate" }
        throw "Found $($found.Count) OBS installations. Select one using -ObsRoot."
    }
    $ObsRoot = $found[0]
}
Assert-PlainPath $ObsRoot
$ObsRoot = [IO.Path]::GetFullPath($ObsRoot).TrimEnd('\')
if ($ObsRoot.Length -le 2 -or ($PSScriptRoot + '\').StartsWith("$ObsRoot\", [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Extract the release outside the OBS directory, and pass the OBS installation folder.'
}
$exe = "$ObsRoot\bin\64bit\obs64.exe"
Assert-PlainPath $exe
Assert-X64 $exe
Write-Host "OBS: $ObsRoot"
Assert-Stopped
if (!$Rollback) { Assert-Dependencies }

$id = if ($Rollback) { $Rollback } else { [guid]::NewGuid().ToString('N') }
$backup = "$ObsRoot\.livestage-backups\$id"
$receipt = "$backup\receipt.json"
Assert-PlainPath $receipt
if ($Rollback) {
    $record = [IO.File]::ReadAllText($receipt) | ConvertFrom-Json
    if ($record.version -ne $manifest.version -or $record.root -ne $ObsRoot -or
        $record.package -ne (Get-FileDigest $manifestPath) -or $record.second -isnot [bool]) {
        throw 'Rollback requires the original release and OBS directory.'
    }
    $second = $record.second
} else {
    if ([IO.Directory]::Exists($backup)) { throw "Backup already exists: $backup" }
    $second = (Get-FileDigest "$ObsRoot\plugins\obs-livestage\obs-livestage.dll") -ne '-'
    $record = [ordered]@{
        version = $manifest.version; root = $ObsRoot; package = Get-FileDigest $manifestPath
        second = $second; before = [ordered]@{}
    }
}
$map = Get-TargetMap $second
$changes = @()
foreach ($relative in $map.Keys) {
    $target = "$ObsRoot\$relative"
    $saved = "$backup\original\$relative"
    $name = $map[$relative]
    $current = Get-FileDigest $target
    $installed = $hashes[$name]
    if ($Rollback) {
        $before = $record.before.$relative
        if ($before -notmatch '^(?:-|[0-9a-f]{64})$') { throw "Invalid receipt: $relative" }
        if ($current -eq $before) { continue }
        if ($current -ne $installed) { throw "Modified since install: $target" }
        if ((Get-FileDigest $saved) -ne $before) { throw "Invalid backup: $saved" }
    } else {
        $record.before[$relative] = $current
        if ($current -eq $installed) { continue }
        $before = $current
    }
    $changes += [pscustomobject]@{
        Target = $target; Saved = $saved; Source = "$PSScriptRoot\$name"
        Before = $before; Installed = $installed
    }
    if ($WhatIfPreference -and !$Rollback -and $current -ne '-' -and $name -like 'payload/data/templates/*') {
        Write-Host "Existing template will be backed up and replaced: $target"
    }
}
Write-Host "Second layout: $second. Files to change: $($changes.Count)."
if (!$changes.Count) { Write-Host 'Already up to date.'; return }
$action = if ($Rollback) { "Rollback $id" } else { "Install Livestage $($manifest.version) with backup" }
if (!$PSCmdlet.ShouldProcess($ObsRoot, $action)) { return }
# Don't let two simultaneous Agent installs undo each other's writes. Check
# the plan again inside the lock before creating a backup or changing files.
$gate = [Threading.Mutex]::new($false, 'Global\Livestage.ObsPlugin.Install')
$held = $false
try {
    try { $held = $gate.WaitOne(0) }
    catch [Threading.AbandonedMutexException] { $held = $true }
    if (!$held) { throw 'Another Livestage installer is running.' }
    foreach ($change in $changes) {
        $expected = if ($Rollback) { $change.Installed } else { $change.Before }
        if ((Get-FileDigest $change.Target) -ne $expected) { throw "File changed: $($change.Target)" }
    }
    Assert-Stopped
    if ($Rollback) {
        foreach ($change in $changes) {
            Set-CheckedFile $change.Target $change.Installed $change.Before $change.Saved
        }
        Write-Host "Restored $id. Backup retained."
        return
    }

    # Save and verify all originals before the first replacement. Keep a receipt even
    # after failure so an interrupted operation can be resumed with -Rollback.
    [void][IO.Directory]::CreateDirectory($backup)
    foreach ($change in $changes) {
        if ($change.Before -eq '-') { continue }
        Assert-PlainPath $change.Saved
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($change.Saved))
        [IO.File]::Copy($change.Target, $change.Saved, $false)
        if ((Get-FileDigest $change.Saved) -ne $change.Before) { throw "Backup failed: $($change.Target)" }
    }
    [IO.File]::WriteAllText($receipt, ($record | ConvertTo-Json -Depth 4))
    Write-Host "Backup: $backup"
    Write-Host "Rollback: .\install.ps1 -ObsRoot '$($ObsRoot.Replace("'","''"))' -Rollback $id"
    $attempted = @()
    try {
        Assert-Stopped
        foreach ($change in $changes) {
            $attempted += $change
            Set-CheckedFile $change.Target $change.Before $change.Installed $change.Source
        }
    } catch {
        $reason = $_
        [array]::Reverse($attempted)
        foreach ($change in $attempted) {
            try {
                if ((Get-FileDigest $change.Target) -ne $change.Before) {
                    Set-CheckedFile $change.Target $change.Installed $change.Before $change.Saved
                }
            } catch { Write-Warning "Recovery incomplete: $_. See $receipt" }
        }
        throw $reason
    }
    Write-Host "Installed and verified $($changes.Count) files. OBS was not started."
} finally {
    if ($held) { $gate.ReleaseMutex() }
    $gate.Dispose()
}
