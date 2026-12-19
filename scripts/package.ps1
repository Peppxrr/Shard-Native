# Makes the Windows release files from a finished Release build.
#
#   powershell -File scripts/package.ps1 [-BuildDir build/windows-release] [-OutDir dist/<version>]
#                                        [-Previous <folder>] [-ReleaseNotes <file.md>] [-StageOnly]
#
# 1. Copies exactly the files of packaging/windows/layout.json into
#    <OutDir>/app and refuses anything missing or extra.
# 2. Checks the copy: the Game Capture payload gate on app/obs-hook, every DLL
#    an executable imports is in the folder or part of Windows and no DLL is
#    there for nothing, no path of the build machine in the executables,
#    versions match VERSION.
# 3. Writes THIRD-PARTY-NOTICES.txt and the size report, and fails when a
#    size budget of packaging/size-budget.json is exceeded.
# 4. Unless -StageOnly: packs the folder with vpk into <OutDir>/release
#    (Setup.exe, portable zip, full package, a delta against -Previous,
#    releases.win.json) and writes SHA256SUMS.txt.
#
# -Previous is a folder with the last release's releases.win.json and full
# package (release.yml downloads them); without it there is no delta.
# The build must be configured with -DSHARD_UI_USE_SOURCE_ASSETS=OFF.
param(
  [string]$BuildDir = "",
  [string]$OutDir = "",
  [string]$Previous = "",
  [string]$ReleaseNotes = "",
  [switch]$StageOnly,
  [string]$Vpk = "",
  # For scripts/test-package.ps1.
  [string]$Layout = ""
)
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"

$root = Split-Path $PSScriptRoot -Parent
$version = (Get-Content (Join-Path $root "VERSION") -Raw).Trim()
if (-not $BuildDir) { $BuildDir = Join-Path $root "build/windows-release" }
if (-not $OutDir) { $OutDir = Join-Path $root "dist/$version" }
$BuildDir = (Resolve-Path -LiteralPath $BuildDir).Path
New-Item -ItemType Directory -Force $OutDir | Out-Null
$OutDir = (Resolve-Path -LiteralPath $OutDir).Path

# Product identity. packTitle names the shortcuts, which must stay "Shard"
# (docs/MOVING.md); packId names the install folder %LOCALAPPDATA%\Shard.
$packId = "Shard"
$packTitle = "Shard"
$channel = "win"

function Fail([string]$message) { throw "package: $message" }

# Dependencies come from the same place as for the build (scripts/dev.ps1).
$cache = Get-Content (Join-Path $BuildDir "CMakeCache.txt")
function Get-CacheValue([string]$name) {
  $line = $cache | Where-Object { $_ -match "^$name(:[A-Z]+)?=" } | Select-Object -First 1
  if ($line) { return ($line -split "=", 2)[1] } else { return "" }
}
if ((Get-CacheValue "CMAKE_BUILD_TYPE") -ne "Release") { Fail "$BuildDir is not a Release build" }
if ((Get-CacheValue "SHARD_UI_USE_SOURCE_ASSETS") -notmatch "^(OFF|0|FALSE|NO)$") {
  Fail "configure the build with -DSHARD_UI_USE_SOURCE_ASSETS=OFF; otherwise shard.exe reads its assets from this checkout"
}
$depsRoot = Get-CacheValue "SHARD_DEPS_ROOT"
if (-not $depsRoot) { $depsRoot = $root }
$vcpkgInstalled = Get-CacheValue "VCPKG_INSTALLED_DIR"
if (-not $vcpkgInstalled) { $vcpkgInstalled = Join-Path $depsRoot "vcpkg_installed" }

$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio/Installer/vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { Fail "no Visual Studio installation with the C++ toolset" }
$tools = Get-ChildItem (Join-Path $vs "VC/Tools/MSVC") -Directory | Where-Object { $_.Name -match '^\d+(\.\d+)+$' } |
  Sort-Object { [version]$_.Name } | Select-Object -Last 1
$dumpbin = Join-Path $tools.FullName "bin/Hostx64/x64/dumpbin.exe"
# App-local copies of the C++ runtime must be at least as new as the compiler
# that built the executables, so take the newest redistributable folder.
$crt = Get-ChildItem (Join-Path $vs "VC/Redist/MSVC") -Directory | Where-Object { $_.Name -match '^\d+(\.\d+)+$' } |
  Sort-Object { [version]$_.Name } | Select-Object -Last 1 |
  ForEach-Object { Get-ChildItem (Join-Path $_.FullName "x64") -Directory -Filter "Microsoft.VC*.CRT" } | Select-Object -First 1
if (-not $crt) { Fail "no Visual C++ redistributable folder under $vs" }

$roots = @{
  build = $BuildDir
  repo = $root
  vcpkg = Join-Path $vcpkgInstalled "x64-windows/bin"
  ffmpeg = Join-Path $depsRoot "vendor/ffmpeg/bin"
  crt = $crt.FullName
}

# 1. The app folder.
$app = Join-Path $OutDir "app"
if (Test-Path -LiteralPath $app) { Remove-Item -LiteralPath $app -Recurse -Force }
New-Item -ItemType Directory -Force $app | Out-Null
if (-not $Layout) { $Layout = Join-Path $root "packaging/windows/layout.json" }
$files = Get-Content -LiteralPath $Layout -Raw | ConvertFrom-Json
$expected = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
$generated = @()

function Copy-Into([string]$source, [string]$relative) {
  $item = Get-Item -LiteralPath $source -Force -ErrorAction SilentlyContinue
  if (-not $item -or $item.PSIsContainer) { Fail "missing $source (for $relative)" }
  if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { Fail "$source is a link" }
  $target = Join-Path $app $relative
  New-Item -ItemType Directory -Force (Split-Path $target) | Out-Null
  Copy-Item -LiteralPath $source -Destination $target
  if (-not $expected.Add($relative.Replace('\', '/'))) { Fail "$relative is listed twice" }
}

foreach ($entry in $files.files) {
  if ($entry.from -eq "generated") {
    $generated += $entry.path
    [void]$expected.Add($entry.path)
    continue
  }
  $base = $roots[$entry.from]
  if (-not $base) { Fail "unknown root '$($entry.from)' in layout.json" }
  $name = if ($entry.source) { $entry.source } else { $entry.path }
  Copy-Into (Join-Path $base $name) $entry.path
}
foreach ($folder in $files.folders) {
  $base = Join-Path $roots[$folder.from] $folder.source
  foreach ($file in Get-ChildItem -LiteralPath $base -Recurse -File -Force) {
    $relative = $file.FullName.Substring($base.Length + 1).Replace('\', '/')
    if (@($folder.exclude | Where-Object { $_ -and $relative -like $_ }).Count) { continue }
    if ($folder.extensions -notcontains $file.Extension.ToLowerInvariant()) {
      Fail "unexpected kind of file in $($folder.source): $relative (only $($folder.extensions -join ' '))"
    }
    Copy-Into $file.FullName "$($folder.path)/$relative"
  }
}

# Generated files.
$notices = Join-Path $app "THIRD-PARTY-NOTICES.txt"
# The python3 and python of WindowsApps are Microsoft Store shortcuts, not Python.
$python = Get-Command python, python3 -CommandType Application -ErrorAction SilentlyContinue |
  Where-Object { $_.Source -notlike "*\WindowsApps\*" } | Select-Object -First 1
if (-not $python) { Fail "Python 3 is needed to write the third-party notices" }
& $python.Source -I (Join-Path $PSScriptRoot "make_notices.py") --platform windows --vcpkg (Join-Path $vcpkgInstalled "x64-windows") `
  --ffmpeg $roots.ffmpeg --out $notices
if ($LASTEXITCODE -ne 0) { Fail "make_notices.py failed" }
foreach ($name in $generated) {
  if (-not (Test-Path -LiteralPath (Join-Path $app $name))) { Fail "$name was not generated" }
}

# Exactly the listed files, nothing else.
$present = @(Get-ChildItem -LiteralPath $app -Recurse -File -Force | ForEach-Object { $_.FullName.Substring($app.Length + 1).Replace('\', '/') })
$extra = @($present | Where-Object { -not $expected.Contains($_) })
$missing = @($expected | Where-Object { $present -notcontains $_ })
if ($extra) { Fail "files that are not in layout.json: $($extra -join ', ')" }
if ($missing) { Fail "files that were not staged: $($missing -join ', ')" }
Write-Host "==> Staged $($present.Count) files in $app"

# 2. Checks on the copy.
& powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot "verify-payload.ps1") `
  -PayloadDir (Join-Path $app "obs-hook") -Staged
if ($LASTEXITCODE -ne 0) { Fail "the Game Capture payload gate refused the staged obs-hook folder" }

$staged = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
Get-ChildItem -LiteralPath $app -File -Filter *.dll | ForEach-Object { [void]$staged.Add($_.Name) }
$system = Join-Path $env:SystemRoot "System32"
$redistributable = '^(msvcp|vcruntime|concrt|vccorlib)\d+.*\.dll$'
$programs = @(Get-ChildItem -LiteralPath $app -File | Where-Object { $_.Extension -in ".exe", ".dll" }) +
  @(Get-ChildItem -LiteralPath (Join-Path $app "obs-hook") -File -Filter "get-graphics-offsets*.exe")
$needed = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
foreach ($program in $programs) {
  $imports = (& $dumpbin /nologo /dependents $program.FullName) | Where-Object { $_ -match '^\s+(\S+\.dll)\s*$' } | ForEach-Object { $Matches[1] }
  foreach ($dll in $imports) {
    if ($dll -ne $program.Name) { [void]$needed.Add($dll) }
    if ($staged.Contains($dll) -or $dll -match '^(api|ext)-ms-win-') { continue }
    if ($dll -notmatch $redistributable -and (Test-Path -LiteralPath (Join-Path $system $dll))) { continue }
    Fail "$($program.Name) needs $dll, which is neither in the app folder nor part of Windows"
  }
}
$unused = @($staged | Where-Object { -not $needed.Contains($_) })
if ($unused) { Fail "no program or library in the app folder uses $($unused -join ', ')" }
Write-Host "==> Every imported DLL is in the app folder or part of Windows, and every DLL there is used"

# Every third-party file is named in the notices.
$noticeText = Get-Content -LiteralPath $notices -Raw
foreach ($file in Get-ChildItem -LiteralPath $app -Recurse -File | Where-Object { $_.Extension -in ".dll", ".ttf" }) {
  if (-not $noticeText.Contains($file.Name)) { Fail "$($file.Name) is not covered by packaging/third-party.json" }
}

# A path of the build machine in an executable means it reads files from there.
$sourceAssets = [Text.Encoding]::UTF8.GetBytes(($root -replace '\\', '/') + "/ui/assets")
foreach ($program in Get-ChildItem -LiteralPath $app -File -Filter *.exe) {
  $bytes = [IO.File]::ReadAllBytes($program.FullName)
  $text = [Text.Encoding]::GetEncoding(28591).GetString($bytes)
  if ($text.Contains([Text.Encoding]::GetEncoding(28591).GetString($sourceAssets))) {
    Fail "$($program.Name) contains the path of this checkout's assets; rebuild with -DSHARD_UI_USE_SOURCE_ASSETS=OFF"
  }
}
foreach ($exe in "shard.exe", "shardcore.exe", "shard-export.exe") {
  $fileVersion = (Get-Item -LiteralPath (Join-Path $app $exe)).VersionInfo.ProductVersion
  if (-not $fileVersion -or -not $fileVersion.StartsWith($version)) { Fail "$exe is version '$fileVersion', VERSION says $version" }
}

# 3. Sizes.
$groups = [ordered]@{
  "executables" = { param($p) $p -match '^(shard|shardcore|shard-export)\.exe$' }
  "ffmpeg" = { param($p) $p -match '^(avcodec|avfilter|avformat|avutil|swresample|swscale)-\d+\.dll$|^FFmpeg-README' }
  "c++ runtime" = { param($p) $p -match '^(msvcp|vcruntime)' }
  "ui libraries" = { param($p) $p -match '\.dll$' -and $p -notmatch '/' }
  "obs-hook" = { param($p) $p -like 'obs-hook/*' }
  "assets" = { param($p) $p -like 'assets/*' }
  "licences" = { param($p) $true }
}
$sizes = [ordered]@{}
foreach ($key in $groups.Keys) { $sizes[$key] = [int64]0 }
foreach ($relative in $present) {
  $length = (Get-Item -LiteralPath (Join-Path $app $relative)).Length
  foreach ($key in $groups.Keys) {
    if (& $groups[$key] $relative) { $sizes[$key] += $length; break }
  }
}
$appBytes = [int64]($sizes.Values | Measure-Object -Sum).Sum
$report = [ordered]@{ version = $version; appFolder = $appBytes; groups = $sizes; files = [ordered]@{} }
foreach ($relative in ($present | Sort-Object)) { $report.files[$relative] = (Get-Item -LiteralPath (Join-Path $app $relative)).Length }

$budget = (Get-Content (Join-Path $root "packaging/size-budget.json") -Raw | ConvertFrom-Json).windows
function Test-Budget([string]$name, [int64]$bytes) {
  $limit = [int64]$budget.$name
  $report["budget_$name"] = $limit
  if ($bytes -gt $limit) { Fail ("{0} is {1:N0} bytes, over the budget of {2:N0} in packaging/size-budget.json" -f $name, $bytes, $limit) }
}
Test-Budget "appFolder" $appBytes

function Write-Report {
  $report | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $OutDir "size-report.json") -Encoding utf8
  Write-Host ""
  Write-Host ("Shard {0} for Windows" -f $version)
  foreach ($key in $sizes.Keys) { Write-Host ("  {0,-14} {1,8:N1} MB" -f $key, ($sizes[$key] / 1MB)) }
  Write-Host ("  {0,-14} {1,8:N1} MB  (old Electron app: 399.8 MB installed)" -f "app folder", ($appBytes / 1MB))
  foreach ($name in "setup", "portable", "fullPackage", "deltaPackage", "installed") {
    if ($report.Contains($name)) { Write-Host ("  {0,-14} {1,8:N1} MB" -f $name, ($report[$name] / 1MB)) }
  }
}

if ($StageOnly) {
  Write-Report
  Write-Host "==> Staged and checked; -StageOnly, so no packages"
  exit 0
}

# 4. Velopack packages.
if (-not $Vpk) { $Vpk = Join-Path $root "tmp/tools/vpk/$((Get-Content (Join-Path $root 'runtime-dependencies.json') -Raw | ConvertFrom-Json).vpk.version)/tools/net10.0/any/vpk.dll" }
if (-not (Test-Path -LiteralPath $Vpk)) { Fail "vpk not found at $Vpk; run scripts/fetch-vpk.ps1" }
$release = Join-Path $OutDir "release"
if (Test-Path -LiteralPath $release) { Remove-Item -LiteralPath $release -Recurse -Force }
New-Item -ItemType Directory -Force $release | Out-Null

$previousFiles = @()
if ($Previous) {
  # vpk makes a delta from the newest full package it finds next to the feed.
  $feed = Join-Path $Previous "releases.$channel.json"
  if (-not (Test-Path -LiteralPath $feed)) { Fail "no releases.$channel.json in $Previous" }
  Copy-Item -LiteralPath $feed $release
  $last = (Get-Content -LiteralPath $feed -Raw | ConvertFrom-Json).Assets | Where-Object Type -eq "Full" |
    Sort-Object { [version]($_.Version -replace '-.*$', '') } | Select-Object -Last 1
  if ($last) {
    $package = Join-Path $Previous $last.FileName
    if (-not (Test-Path -LiteralPath $package)) { Fail "the previous full package $($last.FileName) is not in $Previous" }
    $actual = (Get-FileHash -LiteralPath $package -Algorithm SHA1).Hash
    if ($last.SHA1 -and $actual -ne $last.SHA1.ToUpperInvariant()) { Fail "$($last.FileName) does not match the previous feed" }
    Copy-Item -LiteralPath $package $release
    $previousFiles += $last.FileName
  }
}

$notes = Join-Path $OutDir "release-notes.md"
if ($ReleaseNotes) {
  Copy-Item -LiteralPath $ReleaseNotes $notes
} else {
  # The section "## <version>" of CHANGELOG.md, like the old release script.
  $changelog = Join-Path $root "CHANGELOG.md"
  $section = @()
  if (Test-Path -LiteralPath $changelog) {
    $inside = $false
    foreach ($line in Get-Content -LiteralPath $changelog) {
      if ($line -match '^## ') { $inside = $line.Trim() -eq "## $version"; continue }
      if ($inside) { $section += $line }
    }
  }
  if (-not ($section -join "").Trim()) { $section = @("Shard $version") }
  Set-Content -LiteralPath $notes -Value ($section -join "`n").Trim() -Encoding utf8
}

$dotnet = Get-Command dotnet -ErrorAction SilentlyContinue
if (-not $dotnet) { Fail ".NET $((Get-Content (Join-Path $root 'runtime-dependencies.json') -Raw | ConvertFrom-Json).vpk.dotnet) is needed to run vpk" }
& $dotnet.Source $Vpk --skip-updates --yes pack `
  --packId $packId --packVersion $version --packDir $app --mainExe shard.exe `
  --packTitle $packTitle --packAuthors "Shard contributors" `
  --icon (Join-Path $root "ui/assets/app-icons/icon.ico") `
  --releaseNotes $notes --channel $channel --runtime win-x64 --outputDir $release `
  --delta BestSize --shortcuts "Desktop,StartMenuRoot" --aumid "com.shard.app"
if ($LASTEXITCODE -ne 0) { Fail "vpk pack failed ($LASTEXITCODE)" }
foreach ($name in $previousFiles) { Remove-Item -LiteralPath (Join-Path $release $name) }
# For vpk's own upload command and for Squirrel, which Shard never used.
foreach ($name in "assets.$channel.json", "RELEASES") {
  Remove-Item -LiteralPath (Join-Path $release $name) -ErrorAction SilentlyContinue
}

$assets = @(Get-ChildItem -LiteralPath $release -File | Sort-Object Name)
foreach ($asset in $assets) {
  switch -Regex ($asset.Name) {
    '-Setup\.exe$' { $report.setup = $asset.Length; Test-Budget "setup" $asset.Length }
    '-Portable\.zip$' { $report.portable = $asset.Length; Test-Budget "portable" $asset.Length }
    '-full\.nupkg$' { $report.fullPackage = $asset.Length; Test-Budget "fullPackage" $asset.Length }
    '-delta\.nupkg$' { $report.deltaPackage = $asset.Length }
  }
}
if (-not $report.Contains("setup") -or -not $report.Contains("fullPackage")) { Fail "vpk did not write Setup.exe and the full package" }
# What Velopack puts on disk: the app folder, Update.exe and the full package
# it keeps for the next delta. Update.exe is measured in the portable zip.
Add-Type -AssemblyName System.IO.Compression.FileSystem
$portable = $assets | Where-Object Name -like "*-Portable.zip" | Select-Object -First 1
if ($portable) {
  $zip = [IO.Compression.ZipFile]::OpenRead($portable.FullName)
  try { $updater = $zip.Entries | Where-Object FullName -eq "Update.exe" | Select-Object -First 1 } finally { $zip.Dispose() }
  if ($updater) { $report.installed = $appBytes + $report.fullPackage + $updater.Length; Test-Budget "installed" $report.installed }
}
$lines = foreach ($asset in $assets) {
  "{0}  {1}" -f (Get-FileHash -LiteralPath $asset.FullName -Algorithm SHA256).Hash.ToLowerInvariant(), $asset.Name
}
Set-Content -LiteralPath (Join-Path $release "SHA256SUMS.txt") -Value $lines -Encoding ascii
Write-Report
Write-Host "==> Release files in $release"
