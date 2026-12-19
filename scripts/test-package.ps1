# Proves that scripts/package.ps1 refuses an incomplete or unexpected app
# folder. Needs a Release build configured with -DSHARD_UI_USE_SOURCE_ASSETS=OFF.
#
# Usage: powershell -File scripts/test-package.ps1 [-BuildDir build/windows-release]
param([string]$BuildDir = "")
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$temp = Join-Path ([IO.Path]::GetTempPath()) ("shard-package-test-" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force $temp | Out-Null
$passed = 0

function Invoke-Package([string]$layout) {
  $arguments = @("-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File", (Join-Path $PSScriptRoot "package.ps1"),
    "-StageOnly", "-OutDir", (Join-Path $temp "out"), "-Layout", $layout)
  if ($BuildDir) { $arguments += @("-BuildDir", $BuildDir) }
  $previous = $ErrorActionPreference
  $ErrorActionPreference = "Continue"
  $text = & powershell.exe @arguments 2>&1 | Out-String
  $ErrorActionPreference = $previous
  return @{ code = $LASTEXITCODE; text = ($text -replace '\s+', ' ') }
}

function Test-Layout([string]$label, [scriptblock]$change, [string]$reason) {
  $json = Get-Content (Join-Path $root "packaging/windows/layout.json") -Raw | ConvertFrom-Json
  & $change $json
  $file = Join-Path $temp "layout.json"
  $json | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $file -Encoding utf8
  $result = Invoke-Package $file
  if ($reason) {
    if ($result.code -eq 0) { throw "$label MUST fail" }
    if ($result.text -notmatch $reason) { throw "$label failed for another reason than '$reason': $($result.text)" }
    Write-Host "  refused: $label"
  } elseif ($result.code -ne 0) {
    throw "$label must pass: $($result.text)"
  } else {
    Write-Host "  accepted: $label"
  }
  $script:passed++
}

try {
  Test-Layout "the real layout" { param($j) } ""
  Test-Layout "a DLL left out" { param($j) $j.files = @($j.files | Where-Object path -ne "libz.dll") } "needs libz\.dll"
  Test-Layout "a DLL nothing uses" { param($j) $j.files += [pscustomobject]@{ path = "brotlienc.dll"; from = "vcpkg" } } "uses brotlienc\.dll"
  Test-Layout "a font without a licence notice" {
    param($j) $j.files += [pscustomobject]@{ path = "assets/fonts/Other.ttf"; from = "repo"; source = "ui/assets/fonts/Inter.ttf" }
  } "Other\.ttf is not covered"
  Test-Layout "a file that does not exist" { param($j) $j.files += [pscustomobject]@{ path = "missing.dll"; from = "build" } } "missing .*missing\.dll"
  Test-Layout "a file type that assets may not hold" {
    param($j) ($j.folders | Where-Object path -eq "assets").extensions = @(".rml", ".rcss", ".svg", ".png", ".ico", ".wav", ".json", ".txt", ".md")
  } "unexpected kind of file"
  Test-Layout "an official payload file left out" {
    param($j) $j.files = @($j.files | Where-Object path -ne "obs-hook/inject-helper32.exe")
  } "payload missing"
  Test-Layout "an unlisted program in obs-hook" {
    param($j) $j.files += [pscustomobject]@{ path = "obs-hook/shard.exe"; from = "build"; source = "ui/shard.exe" }
  } "Unexpected file in the Game Capture payload"
  Write-Host "PASS package checks ($passed cases)"
} finally {
  Remove-Item -LiteralPath $temp -Recurse -Force -ErrorAction SilentlyContinue
}
