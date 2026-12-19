# Packs a small test program with vpk in two versions and lets it update
# itself for real: feed, download, Update.exe, restart. Needs a Release build
# and vpk (scripts/fetch-vpk.ps1).
#
#   powershell -File scripts/test-update-roundtrip.ps1 [-BuildDir build/windows-release] [-Vpk <vpk.dll>]
#
# The program is tests/update_fixture.cpp, its id is ShardUpdateTest, and it
# lives as a portable folder below the system's temporary folder: no uninstall
# entry, no shortcuts, nothing of an installed Shard. The folder and the
# updater's log are removed at the end.
#
# -Installer also installs it with Setup.exe and uninstalls it again. That
# writes to the registry of the current user, so it is meant for a virtual
# machine or a build server and refuses to run elsewhere without -Force.
param(
  [string]$BuildDir = "",
  [string]$Vpk = "",
  [switch]$Installer,
  [switch]$Force
)
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"

$root = Split-Path $PSScriptRoot -Parent
$id = "ShardUpdateTest"
if (-not $BuildDir) { $BuildDir = Join-Path $root "build/windows-release" }
$fixture = Join-Path $BuildDir "ui/src/update/tests/shard_update_fixture.exe"
if (-not (Test-Path -LiteralPath $fixture)) { throw "build shard_update_fixture first: $fixture" }
$pin = (Get-Content (Join-Path $root "runtime-dependencies.json") -Raw | ConvertFrom-Json).vpk
if (-not $Vpk) { $Vpk = Join-Path $root "tmp/tools/vpk/$($pin.version)/tools/net10.0/any/vpk.dll" }
if (-not (Test-Path -LiteralPath $Vpk)) { throw "vpk not found at $Vpk; run scripts/fetch-vpk.ps1" }
if ($Installer -and -not $env:CI -and -not $Force) {
  throw "-Installer writes an uninstall entry for the current user; run it in a virtual machine (or with -Force)"
}

$uninstallKey = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\$id"
if (Test-Path $uninstallKey) { throw "$uninstallKey already exists; remove the leftover first" }
$temp = Join-Path ([IO.Path]::GetTempPath()) ("shard-update-roundtrip-" + [guid]::NewGuid().ToString("N"))
$data = Join-Path $temp "data"
New-Item -ItemType Directory -Force $data | Out-Null
$env:SHARD_UPDATE_FIXTURE_DATA = $data
$launches = Join-Path $data "launches.txt"
$passed = 0

function Assert([bool]$condition, [string]$what) {
  if (-not $condition) {
    $log = if (Test-Path -LiteralPath $launches) { Get-Content -LiteralPath $launches -Raw } else { "(never started)" }
    throw "FAILED: $what`n$log"
  }
  Write-Host "  ok: $what"
  $script:passed++
}

function New-Package([string]$version) {
  $app = Join-Path $temp "build-$version"
  $out = Join-Path $temp "packed-$version"
  New-Item -ItemType Directory -Force $app, $out | Out-Null
  Copy-Item -LiteralPath $fixture (Join-Path $app "fixture.exe")
  Set-Content -LiteralPath (Join-Path $app "version.txt") -Value $version -Encoding ascii
  & dotnet $Vpk --skip-updates --yes pack --packId $id --packVersion $version --packDir $app --mainExe fixture.exe `
    --packTitle "Shard update test" --packAuthors "Shard contributors" --channel win --runtime win-x64 --outputDir $out `
    --delta None --shortcuts None | Out-Host
  if ($LASTEXITCODE) { throw "vpk pack failed ($LASTEXITCODE)" }
  return $out
}

# Waits for what the program started leaves behind; it was started here or by
# the updater it started itself.
function Wait-Until([scriptblock]$condition, [int]$seconds = 60) {
  $end = (Get-Date).AddSeconds($seconds)
  while ((Get-Date) -lt $end) {
    if (& $condition) { return $true }
    Start-Sleep -Milliseconds 200
  }
  return $false
}

function Start-Fixture([string]$folder, [string]$feed, [string]$steps) {
  Remove-Item -LiteralPath $launches, (Join-Path $data "state.json") -ErrorAction SilentlyContinue
  $arguments = @("--update-feed", "`"$feed`"")
  if ($steps) { $arguments += @("--do", $steps) }
  $process = Start-Process -FilePath (Join-Path $folder "current/fixture.exe") -ArgumentList $arguments -PassThru -WindowStyle Hidden
  if (-not $process.WaitForExit(150000)) { Stop-Process -Id $process.Id; throw "the test program hangs" }
}
function Get-State { Get-Content -LiteralPath (Join-Path $data "state.json") -Raw | ConvertFrom-Json }
function Get-Installed([string]$folder) { (Get-Content -LiteralPath (Join-Path $folder "current/version.txt") -Raw).Trim() }
function Expand-Portable([string]$packed, [string]$name) {
  $folder = Join-Path $temp $name
  Expand-Archive -LiteralPath (Join-Path $packed "$id-win-Portable.zip") -DestinationPath $folder
  return $folder
}

try {
  $old = New-Package "0.2.0-test"
  $new = New-Package "0.2.1-test"
  $settings = '{"app":{"startWithWindows":true},"kept":"\u00e4"}'
  Set-Content -LiteralPath (Join-Path $data "settings.json") -Value $settings -Encoding utf8 -NoNewline
  $before = (Get-FileHash -LiteralPath (Join-Path $data "settings.json")).Hash

  Write-Host "Update on request"
  $app = Expand-Portable $old "app"
  Start-Fixture $app $old "check"
  Assert ((Get-State).status -eq "up-to-date") "its own version is not an update"

  $broken = Join-Path $temp "broken"
  Copy-Item -LiteralPath $new -Destination $broken -Recurse
  $package = Join-Path $broken "$id-0.2.1-test-full.nupkg"
  $bytes = [IO.File]::ReadAllBytes($package)
  $bytes[[int]($bytes.Length / 2)] = $bytes[[int]($bytes.Length / 2)] -bxor 1
  [IO.File]::WriteAllBytes($package, $bytes)
  Start-Fixture $app $broken "check,download,install"
  Assert ((Get-State).status -eq "error" -and (Get-Installed $app) -eq "0.2.0-test") "one changed bit in the package is refused"
  [IO.File]::WriteAllBytes($package, $bytes[0..([int]($bytes.Length / 3))])
  Start-Fixture $app $broken "check,download,install"
  Assert ((Get-State).status -eq "error" -and (Get-Installed $app) -eq "0.2.0-test") "a package that was cut off is refused"

  Start-Fixture $app $new "check,download,install"
  Assert (Wait-Until { (Test-Path -LiteralPath $launches) -and (Get-Content -LiteralPath $launches -Raw) -match '0\.2\.1-test \w+ normal' }) "the new version started by itself"
  Assert ((Get-Installed $app) -eq "0.2.1-test") "the files are those of the new version"

  Start-Fixture $app $old "check,download,install"
  Assert ((Get-State).status -eq "up-to-date" -and (Get-Installed $app) -eq "0.2.1-test") "an older version is not offered"

  Write-Host "Install on next launch"
  $later = Expand-Portable $old "later"
  Start-Fixture $later $new "check,download,schedule"
  Assert ((Get-State).installOnNextLaunch -and (Get-Installed $later) -eq "0.2.0-test") "scheduling changes nothing yet"
  Start-Fixture $later $new ""
  Assert (Wait-Until { (Test-Path -LiteralPath $launches) -and (Get-Content -LiteralPath $launches -Raw) -match '0\.2\.1-test \w+ normal' }) "the next launch installs and starts the new version"
  Assert ((Get-Installed $later) -eq "0.2.1-test") "the files are those of the new version"

  Assert ((Get-FileHash -LiteralPath (Join-Path $data "settings.json")).Hash -eq $before) "user data is byte for byte the same"
  Assert (-not (Test-Path $uninstallKey)) "a portable folder leaves the registry alone"

  if ($Installer) {
    Write-Host "Setup.exe"
    $installed = Join-Path $temp "installed"
    $setup = Start-Process -FilePath (Join-Path $old "$id-win-Setup.exe") -ArgumentList "--silent", "--installto", "`"$installed`"" -PassThru
    Assert ($setup.WaitForExit(120000) -and $setup.ExitCode -eq 0) "Setup.exe installs without a question"
    Assert (Test-Path $uninstallKey) "Windows lists the program"
    Start-Fixture $installed $new "check,download,install"
    Assert (Wait-Until { (Get-Installed $installed) -eq "0.2.1-test" }) "the installed copy updates in place"
    $remove = Start-Process -FilePath (Join-Path $installed "Update.exe") -ArgumentList "--silent", "uninstall" -PassThru
    Assert ($remove.WaitForExit(120000)) "the uninstaller ends"
    Assert (-not (Test-Path $uninstallKey) -and -not (Test-Path -LiteralPath (Join-Path $installed "current"))) "the program and its entry are gone"
    Assert ((Get-FileHash -LiteralPath (Join-Path $data "settings.json")).Hash -eq $before) "user data is still there"
  }
  Write-Host "PASS update round trip ($passed checks)"
} finally {
  Remove-Item Env:SHARD_UPDATE_FIXTURE_DATA -ErrorAction SilentlyContinue
  # Only the updater of this test; its folder has a random name.
  Get-CimInstance Win32_Process -Filter "Name = 'Update.exe' OR Name = 'fixture.exe'" |
    Where-Object { $_.ExecutablePath -and $_.ExecutablePath.StartsWith($temp, [StringComparison]::OrdinalIgnoreCase) } |
    ForEach-Object { Stop-Process -Id $_.ProcessId -ErrorAction SilentlyContinue }
  if ($Installer -and (Test-Path $uninstallKey)) { Remove-Item $uninstallKey -Recurse }
  Remove-Item -LiteralPath (Join-Path $env:LOCALAPPDATA "velopack/velopack_$id.log") -ErrorAction SilentlyContinue
  Remove-Item -LiteralPath $temp -Recurse -Force -ErrorAction SilentlyContinue
}
