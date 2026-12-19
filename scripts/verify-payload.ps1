# Official signed OBS Game Capture payload gate.
#
# Every file must have the pinned SHA-256 AND a valid Authenticode signature
# made with the pinned certificate. A mismatch fails the build; never skip this
# gate and never rebuild, modify or re-sign the official payload.
#
# The pins are in runtime-dependencies.json. manifest.json lies next to the
# files and is shipped with them, so whoever can replace a file can replace it
# too: it has to agree with the pins but is not trusted by itself.
#
# Usage:
#   powershell -File scripts/verify-payload.ps1
#   powershell -File scripts/verify-payload.ps1 -PayloadDir <dir>           # a copy of the vendor folder
#   powershell -File scripts/verify-payload.ps1 -PayloadDir <obs-hook> -Staged
# -Staged checks the obs-hook folder of a build or package: the official files
# as above, Shard's Vulkan layer descriptions as they are in the source tree,
# and the graphics-offsets helpers. -RuntimeDeps replaces the pins and exists
# for scripts/test-verify-payload.ps1.
param(
  [string]$PayloadDir = "",
  [string]$RuntimeDeps = "",
  [switch]$Staged
)
$ErrorActionPreference = "Stop"

$root = Split-Path $PSScriptRoot -Parent
if (-not $RuntimeDeps) { $RuntimeDeps = Join-Path $root "runtime-dependencies.json" }
if (-not (Test-Path -LiteralPath $RuntimeDeps -PathType Leaf)) {
  throw "runtime-dependencies.json not found: $RuntimeDeps"
}
$pins = Get-Content -LiteralPath $RuntimeDeps -Raw | ConvertFrom-Json
if (-not $PayloadDir) { $PayloadDir = Join-Path $root $pins.obs.hookPayload }
$manifestPath = Join-Path $PayloadDir "manifest.json"
if (-not (Test-Path -LiteralPath $manifestPath -PathType Leaf)) {
  throw "Official OBS Game Capture payload manifest not found: $manifestPath"
}
$manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
if ($manifest.obsVersion -ne $pins.obs.version) {
  throw "OBS Game Capture payload version mismatch: expected $($pins.obs.version), got $($manifest.obsVersion)"
}

# When the pinned OBS submodule is checked out, its commit must match the
# payload release manifest (same check as the old build.ps1).
$obsDir = Join-Path $root "vendor/obs-studio"
if (Test-Path -LiteralPath (Join-Path $obsDir ".git")) {
  $obsCommit = (& git -C $obsDir rev-parse HEAD 2>$null | Out-String).Trim()
  if ($LASTEXITCODE -ne 0 -or $obsCommit -ne $manifest.obsCommit) {
    throw "Embedded OBS source and official payload release mismatch: expected OBS commit $($manifest.obsCommit), got $obsCommit"
  }
}

$files = @($pins.obs.hookPayloadFiles.PSObject.Properties.Name)
$layers = @($pins.obs.hookPayloadLayers.PSObject.Properties.Name)
$programs = @()
if ($Staged) {
  $layerSource = Join-Path $root $pins.obs.hookPayloadStaged.layerSource
  $layers = @(Get-ChildItem -LiteralPath $layerSource -File -Filter *.json | ForEach-Object Name)
  $programs = @($pins.obs.hookPayloadStaged.programs)
}
if ($files.Count -eq 0) { throw "No Game Capture payload files are pinned in $RuntimeDeps" }
$listed = @($manifest.files.PSObject.Properties.Name)
if (Compare-Object $files $listed) {
  throw "Payload manifest does not list the pinned files: $($listed -join ', ')"
}
if ($manifest.signer -cne $pins.obs.hookPayloadSigner) { throw "Payload manifest names another signer: $($manifest.signer)" }
foreach ($name in $files) {
  $pinned = $pins.obs.hookPayloadFiles.$name
  if ($manifest.files.$name.sha256 -ne $pinned.sha256 -or
      $manifest.files.$name.signerThumbprint -ne $pinned.signerThumbprint) {
    throw "Payload manifest does not match the pins for $name"
  }
}
# A program that is not pinned must not travel with the official files.
$extra = @(Get-ChildItem -LiteralPath $PayloadDir -Recurse -File -Force |
  Where-Object { ($files + $layers + $programs + "manifest.json") -notcontains $_.Name -or
    $_.DirectoryName -ne (Resolve-Path -LiteralPath $PayloadDir).ProviderPath.TrimEnd('\') })
if ($extra) { throw "Unexpected file in the Game Capture payload: $($extra.FullName -join ', ')" }

# Shard's own helpers. Without one of them games of that architecture are never
# hooked, which nothing else would report.
foreach ($name in $programs) {
  $path = Join-Path $PayloadDir $name
  if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "Game Capture helper missing: $path" }
}

# The Vulkan layer descriptions are Shard's own. They name the DLL that Vulkan
# loads into games, so they are pinned as well.
foreach ($name in $layers) {
  $path = Join-Path $PayloadDir $name
  if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "Game Capture payload missing: $path" }
  $actual = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
  $wanted = if ($Staged) {
    (Get-FileHash -LiteralPath (Join-Path $layerSource $name) -Algorithm SHA256).Hash.ToLowerInvariant()
  } else {
    $pins.obs.hookPayloadLayers.$name
  }
  if ($actual -ne $wanted) { throw "Vulkan layer description hash mismatch for $path`: $actual" }
}

foreach ($name in $files) {
  $expected = $pins.obs.hookPayloadFiles.$name
  $path = Join-Path $PayloadDir $name
  if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
    throw "Official OBS Game Capture payload missing: $path"
  }
  $actualHash = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
  if ($actualHash -ne $expected.sha256.ToLowerInvariant()) {
    throw "Official OBS Game Capture payload hash mismatch for $path`: expected $($expected.sha256), got $actualHash"
  }

  $signature = Get-AuthenticodeSignature -LiteralPath $path
  $actualSigner = if ($signature.SignerCertificate) {
    $signature.SignerCertificate.GetNameInfo(
      [System.Security.Cryptography.X509Certificates.X509NameType]::SimpleName,
      $false
    )
  } else {
    "<missing>"
  }
  $actualThumbprint = if ($signature.SignerCertificate) {
    $signature.SignerCertificate.Thumbprint
  } else {
    "<missing>"
  }
  # "Catalog" would mean that Windows vouches for the file, not that it carries
  # the publisher's signature itself.
  if ($signature.Status -ne [System.Management.Automation.SignatureStatus]::Valid -or $signature.SignatureType -ne "Authenticode") {
    throw "Official OBS Game Capture payload Authenticode verification failed for $path`: $($signature.Status) $($signature.StatusMessage)"
  }
  if ($actualSigner -cne $pins.obs.hookPayloadSigner -or $actualThumbprint -ne $expected.signerThumbprint) {
    throw "Official OBS Game Capture payload signer mismatch for $path`: expected '$($pins.obs.hookPayloadSigner)'/$($expected.signerThumbprint), got '$actualSigner'/$actualThumbprint"
  }
}
$where = if ($Staged) { " in $PayloadDir" } else { "" }
Write-Host "==> Verified official signed OBS Studio $($manifest.obsVersion) Game Capture payload ($($files.Count) files)$where =="
