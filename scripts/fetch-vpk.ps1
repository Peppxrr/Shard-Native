# Puts the pinned Velopack packaging tool (vpk) into tmp/tools/vpk/<version>/.
#
# vpk is a .NET tool published on nuget.org. It is not installed with
# `dotnet tool install`: the package is a zip, so it is checked against the
# SHA-256 in runtime-dependencies.json and unpacked into the ignored tmp/
# folder, and scripts run it as `dotnet <folder>/tools/net10.0/any/vpk.dll`.
# Nothing outside the checkout changes.
#
# A copy that is already on this computer is used when its hash matches: the
# file given with -Nupkg, or the one in the NuGet package cache. Only without
# one is the package downloaded, from the pinned URL.
#
# Usage: powershell -File scripts/fetch-vpk.ps1 [-Nupkg <vpk.<version>.nupkg>] [-NoDownload]
# Prints the path of vpk.dll on its last line.
param(
  [string]$Nupkg = "",
  [switch]$NoDownload
)
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"

$root = Split-Path $PSScriptRoot -Parent
$pin = (Get-Content (Join-Path $root "runtime-dependencies.json") -Raw | ConvertFrom-Json).vpk
$target = Join-Path $root "tmp/tools/vpk/$($pin.version)"
$dll = Join-Path $target "tools/net10.0/any/vpk.dll"
$marker = Join-Path $target ".sha256"

function Test-Pinned([string]$file) {
  (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash.ToLowerInvariant() -eq $pin.sha256.ToLowerInvariant()
}

if ((Test-Path -LiteralPath $dll) -and (Test-Path -LiteralPath $marker) -and
    (Get-Content -LiteralPath $marker -Raw).Trim() -eq $pin.sha256) {
  Write-Output $dll
  exit 0
}

$candidates = @()
if ($Nupkg) { $candidates += $Nupkg }
$cache = if ($env:NUGET_PACKAGES) { $env:NUGET_PACKAGES } else { Join-Path $env:USERPROFILE ".nuget/packages" }
$candidates += Join-Path $cache "vpk/$($pin.version)/vpk.$($pin.version).nupkg"
$source = $candidates | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Where-Object { Test-Pinned $_ } | Select-Object -First 1

$work = Join-Path ([IO.Path]::GetTempPath()) ("shard-vpk-" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force $work | Out-Null
try {
  if (-not $source) {
    if ($Nupkg) { throw "$Nupkg is not the pinned vpk $($pin.version) package (SHA-256 mismatch or missing)" }
    if ($NoDownload) { throw "vpk $($pin.version) is not on this computer and -NoDownload was given" }
    $source = Join-Path $work "vpk.nupkg"
    Write-Host "Downloading $($pin.url)"
    Invoke-WebRequest -Uri $pin.url -OutFile $source -UseBasicParsing
    if (-not (Test-Pinned $source)) { throw "vpk download does not match the pinned SHA-256; refusing to use it" }
  } else {
    Write-Host "Using the pinned vpk package at $source"
  }
  $zip = Join-Path $work "vpk.zip"
  Copy-Item -LiteralPath $source $zip
  if (Test-Path -LiteralPath $target) { Remove-Item -LiteralPath $target -Recurse -Force }
  New-Item -ItemType Directory -Force $target | Out-Null
  Expand-Archive -LiteralPath $zip -DestinationPath $target
  if (-not (Test-Path -LiteralPath $dll)) { throw "the vpk package has no tools/net10.0/any/vpk.dll" }
  Set-Content -LiteralPath $marker -Value $pin.sha256 -Encoding ascii
} finally {
  Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
}
Write-Output $dll
