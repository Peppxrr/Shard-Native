# Proves that the payload gate checks what it claims to. Every case works on a
# temporary copy. Where a case is about the signature, the pins and the
# manifest of the copy get the changed file's own hash, so that the hash check
# passes and only the signature check can refuse it.
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$gate = Join-Path $PSScriptRoot "verify-payload.ps1"
$realPins = Join-Path $root "runtime-dependencies.json"
$source = Join-Path $root (Get-Content $realPins -Raw | ConvertFrom-Json).obs.hookPayload
$temp = Join-Path ([IO.Path]::GetTempPath()) ("shard-payload-test-" + [guid]::NewGuid().ToString("N"))
$payload = Join-Path $temp "payload"
$pinsCopy = Join-Path $temp "pins.json"

function Reset-Copy {
  if (Test-Path $payload) { Remove-Item -LiteralPath $payload -Recurse -Force }
  New-Item -ItemType Directory -Force $payload | Out-Null
  Copy-Item (Join-Path $source "*") $payload -Force
  Copy-Item $realPins $pinsCopy -Force
}

# The gate of the copy now expects the file as it is.
function Set-Expected([string]$name, [string]$thumbprint = "", [switch]$ManifestOnly) {
  $hash = (Get-FileHash -LiteralPath (Join-Path $payload $name) -Algorithm SHA256).Hash.ToLowerInvariant()
  $targets = @(@{ path = (Join-Path $payload "manifest.json"); get = { param($j) $j.files } })
  if (-not $ManifestOnly) { $targets += @{ path = $pinsCopy; get = { param($j) $j.obs.hookPayloadFiles } } }
  foreach ($target in $targets) {
    $json = Get-Content -LiteralPath $target.path -Raw | ConvertFrom-Json
    $entry = (& $target.get $json).$name
    $entry.sha256 = $hash
    if ($thumbprint) { $entry.signerThumbprint = $thumbprint }
    $json | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $target.path -Encoding utf8
  }
}

function Invoke-Gate([switch]$Staged) {
  $previous = $ErrorActionPreference
  $ErrorActionPreference = "Continue"
  [string[]]$extra = @()
  if ($Staged) { $extra = @("-Staged") }
  $text = & powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $gate -PayloadDir $payload -RuntimeDeps $pinsCopy @extra 2>&1 | Out-String
  $ErrorActionPreference = $previous
  # The console wraps long messages.
  return @{ code = $LASTEXITCODE; text = ($text -replace '\s+', ' ') }
}

$script:passed = 0
function Assert-Rejected([string]$label, [string]$reason, [switch]$Staged) {
  $result = Invoke-Gate -Staged:$Staged
  if ($result.code -eq 0) { throw "$label MUST fail the gate" }
  if ($result.text -notmatch $reason) { throw "$label failed for another reason than '$reason': $($result.text)" }
  Write-Host "  rejected: $label"
  $script:passed++
}

# Bytes of a program without its signature: the certificate table is the last
# part of the file and entry 4 of the data directories.
function Remove-Signature([string]$path) {
  $bytes = [IO.File]::ReadAllBytes($path)
  $optional = [BitConverter]::ToInt32($bytes, 0x3C) + 24
  $directories = $optional + $(if ([BitConverter]::ToUInt16($bytes, $optional) -eq 0x20B) { 112 } else { 96 })
  $entry = $directories + 4 * 8
  $table = [BitConverter]::ToInt32($bytes, $entry)
  if ($table -le 0) { throw "$path carries no signature" }
  for ($i = 0; $i -lt 8; $i++) { $bytes[$entry + $i] = 0 }
  [IO.File]::WriteAllBytes($path, $bytes[0..($table - 1)])
}

New-Item -ItemType Directory -Force $temp | Out-Null
try {
  Reset-Copy
  $clean = Invoke-Gate
  if ($clean.code -ne 0) { throw "a clean copy must pass the gate: $($clean.text)" }
  Write-Host "  accepted: clean copy"

  $pins = Get-Content $realPins -Raw | ConvertFrom-Json
  foreach ($name in $pins.obs.hookPayloadFiles.PSObject.Properties.Name) {
    $target = Join-Path $payload $name
    Reset-Copy
    $bytes = [IO.File]::ReadAllBytes($target)
    $bytes[0x400] = $bytes[0x400] -bxor 0x01
    [IO.File]::WriteAllBytes($target, $bytes)
    Assert-Rejected "$name with one changed byte" "hash mismatch"
    Set-Expected $name -ManifestOnly
    Assert-Rejected "$name changed together with the manifest" "does not match the pins"
    Set-Expected $name
    Assert-Rejected "$name changed, with a matching hash" "Authenticode verification failed.*HashMismatch"

    Reset-Copy
    Remove-Signature $target
    Set-Expected $name
    Assert-Rejected "$name without its signature" "Authenticode verification failed.*NotSigned"

    Reset-Copy
    Remove-Item -LiteralPath $target
    Assert-Rejected "missing $name" "payload missing"
  }

  # A valid signature of another publisher. vswhere.exe is signed by Microsoft
  # and present wherever Shard can be built. It is only read, never started.
  $foreign = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio/Installer/vswhere.exe"
  if ((Get-AuthenticodeSignature -LiteralPath $foreign).Status -ne "Valid") { throw "no validly signed file for the test: $foreign" }
  Reset-Copy
  Copy-Item -LiteralPath $foreign (Join-Path $payload "inject-helper64.exe") -Force
  Set-Expected "inject-helper64.exe"
  Assert-Rejected "file signed by another publisher" "signer mismatch"
  Set-Expected "inject-helper64.exe" (Get-AuthenticodeSignature -LiteralPath $foreign).SignerCertificate.Thumbprint
  Assert-Rejected "other publisher with a matching thumbprint" "signer mismatch"

  # Signed by OBS, but with the certificate of the other kind of file.
  Reset-Copy
  Copy-Item -LiteralPath (Join-Path $source "inject-helper64.exe") (Join-Path $payload "graphics-hook64.dll") -Force
  Set-Expected "graphics-hook64.dll"
  Assert-Rejected "file signed with another OBS certificate" "signer mismatch"

  Reset-Copy
  Copy-Item -LiteralPath $foreign (Join-Path $payload "extra.dll")
  Assert-Rejected "additional program" "Unexpected file"

  Reset-Copy
  $layer = Join-Path $payload "shard-vulkan64.json"
  (Get-Content -LiteralPath $layer -Raw) -replace "graphics-hook64", "other-hook64" | Set-Content -LiteralPath $layer -Encoding utf8
  Assert-Rejected "Vulkan layer that loads another file" "hash mismatch"

  Reset-Copy
  $manifestPath = Join-Path $payload "manifest.json"
  $json = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
  $json.files.PSObject.Properties.Remove("graphics-hook32.dll")
  $json | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $manifestPath -Encoding utf8
  Remove-Item -LiteralPath (Join-Path $payload "graphics-hook32.dll")
  Assert-Rejected "file dropped from the manifest" "does not list the pinned files"

  Reset-Copy
  Remove-Item -LiteralPath $manifestPath
  Assert-Rejected "missing manifest" "manifest not found"

  # The obs-hook folder of a build or package: Shard's layer descriptions and
  # helpers next to the official files.
  $layerSource = Join-Path $root (Get-Content $realPins -Raw | ConvertFrom-Json).obs.hookPayloadStaged.layerSource
  function Reset-Staged {
    Reset-Copy
    Copy-Item (Join-Path $layerSource "*.json") $payload -Force
    foreach ($name in "get-graphics-offsets32.exe", "get-graphics-offsets64.exe") { Copy-Item -LiteralPath $foreign (Join-Path $payload $name) }
  }
  Reset-Staged
  $result = Invoke-Gate -Staged
  if ($result.code -ne 0) { throw "a clean staged folder must pass the gate: $($result.text)" }
  Write-Host "  accepted: clean staged folder"
  Assert-Rejected "staged folder checked as the vendor folder" "Unexpected file"
  $layer = Join-Path $payload "shard-vulkan64.json"
  (Get-Content -LiteralPath $layer -Raw) -replace "graphics-hook64", "other-hook64" | Set-Content -LiteralPath $layer -Encoding utf8
  Assert-Rejected "staged Vulkan layer that loads another file" "hash mismatch" -Staged
  Reset-Staged
  Remove-Item -LiteralPath (Join-Path $payload "get-graphics-offsets32.exe")
  Assert-Rejected "staged folder without the 32-bit helper" "helper missing" -Staged
  Reset-Staged
  Copy-Item -LiteralPath $foreign (Join-Path $payload "helper.exe")
  Assert-Rejected "staged folder with another program" "Unexpected file" -Staged
  Reset-Staged
  $bytes = [IO.File]::ReadAllBytes((Join-Path $payload "graphics-hook32.dll"))
  $bytes[0x400] = $bytes[0x400] -bxor 0x01
  [IO.File]::WriteAllBytes((Join-Path $payload "graphics-hook32.dll"), $bytes)
  Assert-Rejected "staged folder with a changed official file" "hash mismatch" -Staged

  Write-Host "PASS payload gate accepts the clean copy and rejects $($script:passed) kinds of tampering"
} finally {
  Remove-Item -LiteralPath $temp -Recurse -Force -ErrorAction SilentlyContinue
}
