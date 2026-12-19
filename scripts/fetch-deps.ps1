# Fetches the pinned Windows runtime dependencies into ignored vendor/ folders.
# Every download is verified against the SHA-256 in runtime-dependencies.json
# before extraction: never trust a moving "latest" URL or skip a mismatch.
#
# Usage: powershell -File scripts/fetch-deps.ps1 [-SkipFfmpeg] [-SkipVelopack]
param(
  [switch]$SkipFfmpeg,
  [switch]$SkipVelopack
)
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"

$root = Split-Path $PSScriptRoot -Parent
$pins = Get-Content (Join-Path $root "runtime-dependencies.json") -Raw | ConvertFrom-Json

function Get-PinnedArchive {
  param([string]$Url, [string]$Sha256, [string]$Label, [string]$WorkDir)
  New-Item -ItemType Directory -Force $WorkDir | Out-Null
  $zip = Join-Path $WorkDir "$Label.zip"
  Write-Host "Downloading $Url"
  Invoke-WebRequest -Uri $Url -OutFile $zip -UseBasicParsing
  $actual = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLowerInvariant()
  if ($actual -ne $Sha256.ToLowerInvariant()) {
    throw "$Label SHA-256 mismatch`n  expected: $($Sha256.ToLowerInvariant())`n  actual:   $actual`nRefusing to use an unpinned download."
  }
  return $zip
}

$tempRoot = Join-Path ([IO.Path]::GetTempPath()) ("shard-fetch-" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force $tempRoot | Out-Null
try {
  if (-not $SkipFfmpeg) {
    $ffmpeg = $pins.ffmpeg
    $work = Join-Path $tempRoot "ffmpeg"
    $zip = Get-PinnedArchive -Url $ffmpeg.url -Sha256 $ffmpeg.sha256 -Label "ffmpeg" -WorkDir $work
    Expand-Archive -LiteralPath $zip -DestinationPath $work -Force
    $inner = Join-Path $work $ffmpeg.archiveDirectory
    $final = Join-Path $root "vendor/ffmpeg"
    $binDir = Join-Path $final "bin"
    if (Test-Path -LiteralPath $binDir) { Remove-Item -LiteralPath $binDir -Recurse -Force }
    New-Item -ItemType Directory -Force $binDir | Out-Null
    # Shard links the libraries; the programs in older archives are not used.
    foreach ($name in @($ffmpeg.runtimeDlls)) {
      $source = Join-Path $inner "bin/$name"
      if (-not (Test-Path -LiteralPath $source)) { throw "Pinned FFmpeg archive lacks bin/$name" }
      Copy-Item -LiteralPath $source -Destination $binDir -Force
    }
    Copy-Item -LiteralPath (Join-Path $inner "LICENSE") -Destination (Join-Path $binDir "LICENSE.txt") -Force
    Copy-Item -LiteralPath (Join-Path $inner "README.txt") -Destination (Join-Path $binDir "README.txt") -Force
    $licenses = Join-Path $inner "licenses"
    $licenseTarget = Join-Path $final "licenses"
    if (Test-Path -LiteralPath $licenseTarget) { Remove-Item -LiteralPath $licenseTarget -Recurse -Force }
    if (Test-Path -LiteralPath $licenses) { Copy-Item -LiteralPath $licenses -Destination $licenseTarget -Recurse }
    $pins.ffmpeg | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $final "pins.json") -Encoding utf8

    # The archive ships the runtime only. Headers come from the pinned source
    # release and import libraries from the DLLs' export tables.
    & (Join-Path $PSScriptRoot "ffmpeg/make-dev-package.ps1")
    Write-Host "FFmpeg ready at vendor/ffmpeg/bin"
  }

  if (-not $SkipVelopack) {
    $velopack = $pins.velopack
    $work = Join-Path $tempRoot "velopack"
    $zip = Get-PinnedArchive -Url $velopack.url -Sha256 $velopack.sha256 -Label "velopack" -WorkDir $work
    $extract = Join-Path $work "extract"
    Expand-Archive -LiteralPath $zip -DestinationPath $extract -Force
    $final = Join-Path $root "vendor/velopack"
    if (Test-Path -LiteralPath $final) { Remove-Item -LiteralPath $final -Recurse -Force }
    New-Item -ItemType Directory -Force $final | Out-Null
    Copy-Item -Path (Join-Path $extract "*") -Destination $final -Recurse -Force
    Write-Host "Velopack C library ready at vendor/velopack"
  }
} finally {
  Remove-Item -LiteralPath $tempRoot -Recurse -Force -ErrorAction SilentlyContinue
}
