#requires -version 5.1
# Run in a fresh, non-elevated PowerShell process. No OBS or runtime is launched.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Archive)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem
$Archive = (Get-Item -LiteralPath $Archive).FullName
$expected = ([IO.File]::ReadAllText("$Archive.sha256") -split '\s+')[0]
if ((Get-FileHash -LiteralPath $Archive -Algorithm SHA256).Hash -ne $expected) { throw 'Bad zip checksum' }
$base = [IO.Path]::GetFullPath($PSScriptRoot)
$work = [IO.Path]::Combine($base, 's-' + [guid]::NewGuid().ToString('N').Substring(0,10))
$pkg = "$work\zip"
$obs = "$work\obs"
$archiveReader = [IO.Compression.ZipFile]::OpenRead($Archive)
try {
    $wanted = @(& "$PSScriptRoot\install.ps1" -ListPayload) + 'install.ps1' + 'INSTALL.md' + 'manifest.json'
    if (Compare-Object $wanted @($archiveReader.Entries.FullName) -CaseSensitive) { throw 'Unexpected zip contents' }
    if ($archiveReader.Entries.FullName -match 'blc-(?:base\.css|emoticons\.js)$') { throw 'Private files included' }
} finally { $archiveReader.Dispose() }

function Assert-Test([bool]$Condition, [string]$Label) {
    if (!$Condition) { throw "Failed: $Label" }
}

function Assert-Refused([scriptblock]$Action, [string]$Pattern) {
    try { & $Action } catch {
        if ($_.Exception.Message -notmatch $Pattern) { throw }
        return
    }
    throw "Expected rejection: $Pattern"
}

function Set-Fixture([string]$File, [string]$Text) {
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($File))
    [IO.File]::WriteAllText($File, $Text)
}

function Copy-Fixture([string]$File) {
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($File))
    [IO.File]::Copy("$pkg\payload\data\reader\LivestageReader.exe", $File)
}

# Shadow discovery only in the test scope. Explicit -ObsRoot always points at
# a disposable tree and every automatic discovery test is read-only.
function Get-Process {
    [CmdletBinding()]param([string[]]$Name)
    if ($simulateRunning) { [pscustomobject]@{ ProcessName = 'obs64' } }
}
function Get-Command {
    [CmdletBinding()]param([string]$Name, [string]$CommandType)
    if ($Name -ne 'node.exe') { throw "Unexpected discovery: $Name" }
    if ([IO.File]::Exists("$work\node.exe")) { [pscustomobject]@{ Source = "$work\node.exe" } }
}
function Get-Item {
    [CmdletBinding()]param([string]$LiteralPath)
    if ($LiteralPath -eq "$work\node.exe") {
        return [pscustomobject]@{ VersionInfo = [pscustomobject]@{ FileMajorPart = $nodeVersion } }
    }
    if ($LiteralPath -notmatch '^HK(LM|CU):') { throw "Unexpected lookup: $LiteralPath" }
}

$simulateRunning = $false
$previous = @{}
$junction = "$obs\data"
if ([IO.Directory]::Exists($work)) { throw "Unexpected test directory: $work" }
[void][IO.Directory]::CreateDirectory($work)
try {
    [IO.Compression.ZipFile]::ExtractToDirectory($Archive, $pkg)
    $installer = "$pkg\install.ps1"
    Assert-Test ((Get-FileHash -LiteralPath $installer).Hash -eq (Get-FileHash -LiteralPath "$PSScriptRoot\install.ps1").Hash) 'installer differs from checkout'

    foreach ($key in 'ProgramFiles','ProgramFiles(x86)','LOCALAPPDATA','APPDATA','USERPROFILE') {
        $previous[$key] = [Environment]::GetEnvironmentVariable($key)
        [Environment]::SetEnvironmentVariable($key, "$work\pf")
    }
    Copy-Fixture "$obs\bin\64bit\obs64.exe"
    Assert-Refused { & $installer -ObsRoot $obs -WhatIf } 'Missing: Node.*Desktop'
    Copy-Fixture "$work\pf\dotnet\dotnet.exe"
    Copy-Fixture "$work\pf\dotnet\shared\Microsoft.NETCore.App\8.0.42\coreclr.dll"
    Set-Fixture "$work\pf\dotnet\shared\Microsoft.WindowsDesktop.App\8.0.42\PresentationFramework.dll" 'fixture'
    Assert-Refused { & $installer -ObsRoot $obs -WhatIf } 'Missing: Node'
    Set-Fixture "$work\node.exe" 'fixture'
    $nodeVersion = 21
    Assert-Refused { & $installer -ObsRoot $obs -WhatIf } 'Missing: Node'
    $nodeVersion = 22
    $simulateRunning = $true
    Assert-Refused { & $installer -ObsRoot $obs -WhatIf } 'Exit OBS'
    $simulateRunning = $false

    $steam = "$work\lib\steamapps\common\OBS Studio"
    Copy-Fixture "$steam\bin\64bit\obs64.exe"
    Set-Fixture "$work\pf\Steam\steamapps\libraryfolders.vdf" ('"path"  "' + "$work\lib".Replace('\','\\') + '"')
    & $installer -WhatIf
    Copy-Fixture "$work\pf\obs-studio\bin\64bit\obs64.exe"
    Assert-Refused { & $installer -WhatIf } 'Found 2 OBS'
    & $installer -ObsRoot $obs -WhatIf
    Assert-Test ([IO.Directory]::GetDirectories($obs).Length -eq 1) 'dry run wrote files'

    $outside = "$work\outside"
    [void][IO.Directory]::CreateDirectory($outside)
    [void](New-Item -ItemType Junction -Path $junction -Target $outside)
    try { Assert-Refused { & $installer -ObsRoot $obs -WhatIf } 'reparse point' }
    finally { [IO.Directory]::Delete($junction) }
    $sdk = "$pkg\payload\data\sdk.js"
    $contents = [IO.File]::ReadAllBytes($sdk)
    [IO.File]::AppendAllText($sdk,'changed')
    Assert-Refused { & $installer -ObsRoot $obs -WhatIf } 'Package verification failed'
    [IO.File]::WriteAllBytes($sdk, $contents)
    Assert-Test (![IO.Directory]::Exists("$obs\.livestage-backups")) 'backup created on refusal'

    $backups = "$obs\.livestage-backups"
    $dll = "$obs\obs-plugins\64bit\obs-livestage.dll"
    $other = "$obs\plugins\obs-livestage\obs-livestage.dll"
    $data = "$obs\data\obs-plugins\obs-livestage"
    Set-Fixture "$data\custom.css" 'mine'
    & $installer -ObsRoot $obs
    $first = [IO.Path]::GetFileName([IO.Directory]::GetDirectories($backups)[0])
    Assert-Test ([IO.File]::Exists($dll) -and ![IO.File]::Exists($other)) 'fresh layout'
    & $installer -ObsRoot $obs
    Assert-Test ([IO.Directory]::GetDirectories($backups).Length -eq 1) 'duplicate install'
    Set-Fixture "$data\sdk.js" 'edited'
    Assert-Refused { & $installer -ObsRoot $obs -Rollback $first } 'Modified since install'
    Assert-Test ([IO.File]::Exists($dll)) 'rollback preflight was not atomic'
    [IO.File]::Copy($sdk, "$data\sdk.js", $true)
    & $installer -ObsRoot $obs -Rollback $first -WhatIf
    Assert-Test ([IO.File]::Exists($dll)) 'rollback dry run'
    & $installer -ObsRoot $obs -Rollback $first
    Assert-Test (![IO.File]::Exists($dll) -and ![IO.File]::Exists("$data\sdk.js")) 'uninstall'

    Set-Fixture $dll 'old1'
    Set-Fixture $other 'old2'
    Set-Fixture "$data\sdk.js" 'old3'
    & $installer -ObsRoot $obs
    $second = [IO.Directory]::GetDirectories($backups) | Where-Object { [IO.Path]::GetFileName($_) -ne $first }
    Assert-Test ((Get-FileHash -LiteralPath $dll).Hash -eq (Get-FileHash -LiteralPath $other).Hash) 'second layout'
    $saved = "$second\original\data\obs-plugins\obs-livestage\sdk.js"
    Set-Fixture $saved 'damaged backup'
    Assert-Refused { & $installer -ObsRoot $obs -Rollback ([IO.Path]::GetFileName($second)) } 'Invalid backup'
    Set-Fixture $saved 'old3'
    & $installer -ObsRoot $obs -Rollback ([IO.Path]::GetFileName($second))
    Assert-Test ([IO.File]::ReadAllText($dll) -eq 'old1' -and [IO.File]::ReadAllText($other) -eq 'old2') 'dual restore'

    # Allow reads and backups, but a sharing violation must undo earlier writes.
    $lock = [IO.File]::OpenRead("$data\sdk.js")
    try { Assert-Refused { & $installer -ObsRoot $obs } 'Replace' }
    finally { $lock.Dispose() }
    Assert-Test ([IO.File]::ReadAllText($dll) -eq 'old1' -and [IO.File]::ReadAllText($other) -eq 'old2') 'automatic restore'
    Assert-Test ([IO.File]::ReadAllText("$data\sdk.js") -eq 'old3' -and [IO.File]::ReadAllText("$data\custom.css") -eq 'mine') 'unexpected overwrite'
    Write-Host "PASS PowerShell $($PSVersionTable.PSVersion) - archive, preflight, guards, dual install, uninstall, restore, failure recovery."
} finally {
    foreach ($key in $previous.Keys) { [Environment]::SetEnvironmentVariable($key, $previous[$key]) }
    $checked = [IO.Path]::GetFullPath($work)
    if ([IO.Path]::GetDirectoryName($checked) -ne $base -or [IO.Path]::GetFileName($checked) -notmatch '^s-[0-9a-f]{10}$') {
        throw "Refusing test cleanup: $checked"
    }
    if ([IO.Directory]::Exists($junction) -and ([IO.File]::GetAttributes($junction) -band [IO.FileAttributes]::ReparsePoint)) {
        [IO.Directory]::Delete($junction)
    }
    Remove-Item -LiteralPath $checked -Recurse -Force
}
