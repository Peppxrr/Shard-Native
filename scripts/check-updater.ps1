# Checks that a packaged Shard can be updated, before it is published: a
# release whose copies never replace themselves could only be repaired by hand.
#
#   powershell -File scripts/check-updater.ps1 -App <folder>
#
# <folder> is the unpacked portable zip, or the app folder of
# "package.ps1 -StageOnly", around which this puts what Velopack adds.
#
# 1. The program answers the installer's hooks: --veloapp-updated ends it at
#    once. A program without the hooks would open its window during an update.
# 2. The app opened the update service for its installation, updates are
#    switched on and the start went through it: shard --check-updater.
#
# Starts the program from a temporary folder with a temporary data folder. No
# window, no capture, no network, nothing of an installed Shard.
param(
  [Parameter(Mandatory = $true)][string]$App,
  # For trying this script with shard_update_fixture.exe.
  [string]$Program = "shard.exe"
)
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"

$root = Split-Path $PSScriptRoot -Parent
$version = (Get-Content (Join-Path $root "VERSION") -Raw).Trim()
$App = (Resolve-Path -LiteralPath $App).Path
$temp = Join-Path ([IO.Path]::GetTempPath()) ("shard-updater-check-" + [guid]::NewGuid().ToString("N"))
$data = Join-Path $temp "data"
$feed = Join-Path $temp "feed"
New-Item -ItemType Directory -Force $data, $feed | Out-Null

function Invoke-Program([string]$exe, [string[]]$arguments) {
  $out = Join-Path $temp "output.txt"
  $process = Start-Process -FilePath $exe -ArgumentList $arguments -PassThru -WindowStyle Hidden -RedirectStandardOutput $out
  $null = $process.Handle # or ExitCode stays empty
  if (-not $process.WaitForExit(30000)) {
    Stop-Process -Id $process.Id
    throw "$Program $($arguments[0]) did not end within 30 seconds"
  }
  return @{ code = $process.ExitCode; text = (Get-Content -LiteralPath $out -Raw) }
}

try {
  # Outside an installation the hook must be an unknown option. Otherwise the
  # result of step 1 would say nothing.
  $copy = Join-Path $temp "copy"
  New-Item -ItemType Directory $copy | Out-Null
  $inside = if (Test-Path -LiteralPath (Join-Path $App "current")) { Join-Path $App "current" } else { $App }
  if (-not (Test-Path -LiteralPath (Join-Path $inside $Program))) { throw "no $Program in $inside" }
  Copy-Item -Path (Join-Path $inside "*") -Destination $copy -Recurse
  $loose = Join-Path $copy $Program
  if ((Invoke-Program $loose @("--veloapp-updated", $version)).code -eq 0) {
    throw "$Program accepts --veloapp-updated without an installation"
  }

  $installed = Join-Path $temp "app"
  New-Item -ItemType Directory $installed | Out-Null
  if ($inside -ne $App) {
    Copy-Item -Path (Join-Path $App "*") -Destination $installed -Recurse -Force # with the hidden .portable
  } else {
    Move-Item -LiteralPath $copy -Destination (Join-Path $installed "current")
    Set-Content -LiteralPath (Join-Path $installed "Update.exe") -Value "stands in for Velopack's updater" -Encoding ascii
    Set-Content -LiteralPath (Join-Path $installed ".portable") -Value "" -Encoding ascii
    Set-Content -LiteralPath (Join-Path $installed "current/sq.version") -Encoding utf8 -Value @"
<?xml version="1.0" encoding="utf-8"?>
<package xmlns="http://schemas.microsoft.com/packaging/2010/07/nuspec.xsd"><metadata><id>Shard</id><title>Shard</title>
<description>Shard</description><authors>Shard contributors</authors><version>$version</version><channel>win</channel>
<mainExe>$Program</mainExe><os>win</os><rid>win-x64</rid></metadata></package>
"@
  }
  $exe = Join-Path $installed "current/$Program"

  $hook = Invoke-Program $exe @("--veloapp-updated", $version)
  if ($hook.code -ne 0) { throw "the installer's hook was not answered (exit code $($hook.code))" }
  Write-Host "  ok: answers the installer's hooks"

  $check = Invoke-Program $exe @("--check-updater", "--user-data", "`"$data`"", "--update-feed", "`"$feed`"")
  Write-Host (($check.text -split "`r?`n" | Where-Object { $_ } | ForEach-Object { "     $_" }) -join "`n")
  if ($check.code -ne 0) { throw "this package cannot update itself (exit code $($check.code)); it must not be published" }
  Write-Host "  ok: the update service is connected"
  Write-Host "PASS updater check"
} finally {
  Remove-Item -LiteralPath $temp -Recurse -Force -ErrorAction SilentlyContinue
}
