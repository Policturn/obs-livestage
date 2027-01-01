#requires -version 5.1
# Package the reviewed working files, including the sibling WPF project. No Git operation.
[CmdletBinding()]
param([ValidateNotNullOrEmpty()][string]$OutputDir = "$PSScriptRoot\..\..\dist")

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

# Only explicitly reviewed names can enter the archive. Never enumerate data,
# build trees, the reader's .work directory, Git metadata or user profiles.
$plugin = [ordered]@{
    '' = 'LICENSE THIRD-PARTY-NOTICES.txt README.md .gitignore .gitattributes .clang-format .gersemirc buildspec.json CMakeLists.txt CMakePresets.json'
    'cmake/common/' = 'bootstrap.cmake buildnumber.cmake buildspec_common.cmake ccache.cmake compiler_common.cmake helpers_common.cmake osconfig.cmake'
    'cmake/windows/' = 'buildspec.cmake compilerconfig.cmake defaults.cmake helpers.cmake resources/resource.rc.in'
    'src/' = 'plugin-main.c plugin-support.c.in plugin-support.h'
    'src/caption/' = 'caption-manager.cpp caption-manager.hpp segmenter.hpp'
    'src/core/' = @'
agent-actions.cpp agent-templates.cpp agent-templates.hpp bus.cpp bus.hpp config.cpp config.hpp
control.cpp control.hpp diagnostics.cpp diagnostics.hpp http-server.cpp http-server.hpp
journal.cpp journal.hpp livestage-core.cpp livestage-core.hpp panel-actions.cpp panel-actions.hpp
process.cpp process.hpp providers.cpp providers.hpp reader.cpp reader.hpp status.hpp
templates.cpp test-feed.cpp test-feed.hpp ws-util.cpp ws-util.hpp
'@
    'src/danmaku/' = 'danmaku-manager.cpp danmaku-manager.hpp'
    'src/dock/' = 'livestage-dock.cpp livestage-dock.hpp obs-dock.cpp reader-panel.cpp reader-panel.hpp'
    'src/source/' = 'agent-sources.cpp agent-sources.hpp livestage-source.cpp livestage-source.hpp'
    'data/' = 'sdk.js bridge/asr-bridge.mjs bridge/danmaku-bridge.mjs locale/en-US.ini locale/zh-CN.ini'
    'data/templates/' = 'blc-compat/blc-compat.js blc-compat/index.html danmaku-list/index.html live-desk/index.html start/index.html subtitle-bar/index.html'
    'scripts/' = 'preview-server.js'
    'scripts/agent/' = 'README.md client.mjs index.mjs test.mjs tools.mjs'
    'scripts/distribution/' = 'INSTALL.md AGENT-INSTALL.md install.ps1 make-package.ps1 make-source.ps1 test-package.ps1'
    'scripts/mock/' = 'README.md events.mjs index.html relay-test.mjs relay.mjs server.mjs test.mjs upstream.mjs'
    'scripts/tests/' = @'
test-agent-templates.cpp test-bus.cpp test-config.cpp test-dock.cpp test-feed.cpp test-journal.cpp
test-providers.cpp test-segmenter.cpp test-asr-bridge.mjs test-danmaku-offline.cjs test-sdk.cjs
test-mock-ui.cjs test-template-mix.cjs fixtures/blc-skin.css portable/fake-service.mjs portable/test-service.mjs
'@
}
$reader = [ordered]@{
    '' = @'
.gitignore LICENSE README.md LivestageReader.csproj Reader.ico App.xaml App.xaml.cs Assistant.cs
Input.cs InputPackets.cs InputsPage.xaml InputsPage.xaml.cs MainWindow.xaml MainWindow.xaml.cs
NeuralVoice.cs ObsPipe.cs Preferences.cs ReadingQueue.cs Stella.cs StudioShell.xaml StudioShell.xaml.cs
PanelScroll.xaml TemplateExport.cs UsageBook.cs UsageWindow.xaml UsageWindow.xaml.cs Voice.cs WindowFrame.xaml WindowFrame.xaml.cs
'@
    'tests/' = 'Checks.cs CloudChecks.cs ExportChecks.cs NeuralChecks.cs ReaderChecks.csproj Rendering.cs UsageChecks.cs VoiceChecks.cs icon.ps1 mock.mjs'
}

function Assert-LocalPath([string]$Path) {
    if ($Path -notmatch '^[a-z]:\\' -or $Path.Substring(2).Contains(':')) { throw 'Local drive path required.' }
    # Check parents before accessing a leaf that could be redirected by a junction.
    $parent = [IO.Path]::GetDirectoryName($Path)
    if ($parent) { Assert-LocalPath $parent }
    try {
        if ([IO.File]::GetAttributes($Path) -band [IO.FileAttributes]::ReparsePoint) {
            throw "Refusing reparse point: $Path"
        }
    } catch [IO.FileNotFoundException] {
    } catch [IO.DirectoryNotFoundException] {
    }
}

function Assert-PublicText([string]$Name, [string]$Text) {
    # Fail closed on common credential formats. Never print the matched text.
    if ($Name -in 'obs-livestage/scripts/tests/test-config.cpp', 'livestage-reader/tests/ExportChecks.cs') {
        # The credential storage and export tests intentionally contain dummy keys.
        # Ignore only lower-case word labels with both test and placeholder/example.
        $Text = $Text -creplace '\bsk-(?=[a-z-]*\btest\b)(?=[a-z-]*\b(?:placeholder|example)\b)(?:[a-z]+-){2,5}[a-z]+(?![\w-])', ''
    }
    if ($Name -eq 'livestage-reader/tests/Rendering.cs') {
        $Text = $Text -replace '\btest[-_]placeholder\b', ''
    }
    $patterns = @(
        '-----BEGIN [A-Z ]*PRIVATE KEY-----|\b(?:github_pat_|gh[pousr]_|sk-)[\w-]{16,}|\bAKIA[A-Z0-9]{16}'
        '\bBearer\s+[A-Za-z0-9._+/=-]{16,}|https?://[^/\s:@]+:[^/\s@]+@'
        '\b(?:SESSDATA|bili_jct|DedeUserID|access_token|auth_key|api_key|secret_key)=[A-Za-z0-9%_.+/=-]{10,}'
        '(?<!\w)[a-z]:[\\/]+(?:Users[\\/]+[a-z0-9._-]+|[\w-]+ project)[\\/]+'
        '\b(?:token|api_?key|access_?key|password|secret|app_?key|cookie|signature|sessdata|bili_jct)["''\s]*[:=]\s*["''][a-z0-9+/%._=-]{8,}["'']'
    )
    foreach ($pattern in $patterns) {
        if ($Text -match $pattern) {
            $line = 1 + [regex]::Matches($Text.Substring(0, $Text.IndexOf($Matches[0])), "\n").Count
            throw "Review possible credential or local path in $Name at line $line."
        }
    }
}

$repo = [IO.Path]::GetFullPath("$PSScriptRoot\..\..")
$companion = [IO.Path]::GetFullPath("$repo\..\livestage-reader")
$OutputDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDir)
Assert-LocalPath $OutputDir

# Validate the same bytes that will be archived, even if a build is running.
$files = [ordered]@{}
$utf8 = [Text.UTF8Encoding]::new($false, $true)
foreach ($project in 'obs-livestage', 'livestage-reader') {
    if ($project -eq 'obs-livestage') { $root = $repo; $groups = $plugin }
    else { $root = $companion; $groups = $reader }
    foreach ($prefix in $groups.Keys) {
        foreach ($file in $groups[$prefix] -split '\s+') {
            $name = "$project/$prefix$file"
            $source = [IO.Path]::GetFullPath("$root\$prefix$file")
            Assert-LocalPath $source
            if (![IO.File]::Exists($source)) { throw "Missing source: $name" }
            $bytes = [IO.File]::ReadAllBytes($source)
            if (!$bytes.Length) { throw "Empty source: $name" }
            if ($file -ne 'Reader.ico') { Assert-PublicText $name ($utf8.GetString($bytes)) }
            $files.Add($name, $bytes)
        }
    }
}

$spec = $utf8.GetString($files['obs-livestage/buildspec.json']).TrimStart([char]0xFEFF) | ConvertFrom-Json
$version = $spec.version
if ($spec.name -ne 'obs-livestage' -or $version -notmatch '^\d+\.\d+\.\d+$') { throw 'Invalid buildspec.' }
$csproj = [xml]$utf8.GetString($files['livestage-reader/LivestageReader.csproj']).TrimStart([char]0xFEFF)
if ($csproj.Project.PropertyGroup.Version -ne $version) { throw "Reader version must match $version." }

# Refuse incomplete builds when CMake or the WPF implicit compile list changes.
$cmake = $utf8.GetString($files['obs-livestage/CMakeLists.txt'])
foreach ($match in [regex]::Matches($cmake, '\b(?:src|scripts/tests)/[\w./-]+\.(?:cpp|c|hpp|h)\b')) {
    if (!$files.Contains("obs-livestage/$($match.Value)")) { throw "Review new CMake source: $($match.Value)" }
}
foreach ($dir in '', 'tests/') {
    foreach ($path in [IO.Directory]::EnumerateFiles("$companion\$dir")) {
        $file = [IO.Path]::GetFileName($path)
        if ($file -match '\.(?:cs|xaml)$' -and !$files.Contains("livestage-reader/$dir$file")) {
            throw "Review new reader source in livestage-reader/$dir before packaging."
        }
    }
}

$filename = "obs-livestage-$version-source.zip"
$zip = [IO.Path]::Combine($OutputDir, $filename)
foreach ($path in $zip, "$zip.sha256") {
    Assert-LocalPath $path
    if ([IO.File]::Exists($path) -or [IO.Directory]::Exists($path)) { throw "Already exists: $path" }
}
[void][IO.Directory]::CreateDirectory($OutputDir)
$temp = "$zip.$([guid]::NewGuid().ToString('N')).tmp"
try {
    $archive = [IO.Compression.ZipFile]::Open($temp, [IO.Compression.ZipArchiveMode]::Create)
    try {
        # Recreate only the empty local restore source, independent of machine caches.
        $files.Add('livestage-reader/.work/', [byte[]]@())
        foreach ($name in $files.Keys) {
            $entry = $archive.CreateEntry($name, [IO.Compression.CompressionLevel]::Optimal)
            $entry.LastWriteTime = [DateTimeOffset]::new(2000, 1, 1, 0, 0, 0, [TimeSpan]::Zero)
            $stream = $entry.Open()
            try { $stream.Write($files[$name], 0, $files[$name].Length) } finally { $stream.Dispose() }
        }
    } finally { $archive.Dispose() }
    $digest = (Get-FileHash -LiteralPath $temp -Algorithm SHA256).Hash.ToLowerInvariant()
    [IO.File]::WriteAllText("$temp.sha256", "$digest  $filename" + [Environment]::NewLine, [Text.Encoding]::ASCII)
    [IO.File]::Move($temp, $zip)
    [IO.File]::Move("$temp.sha256", "$zip.sha256")
    Write-Host "Created: $zip ($($files.Count - 1) source files)"
    Write-Host "SHA-256: $digest"
} finally {
    foreach ($path in $temp, "$temp.sha256") {
        if ([IO.File]::Exists($path)) { [IO.File]::Delete($path) }
    }
}
