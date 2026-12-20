# Shard Native verification scope router (Windows).
#
# Usage: powershell -File scripts/verify.ps1 [-Scope core,shared,media,ui,release] [-Plan] [-Config Debug|Release]
#
# Each scope builds one part and runs every test CTest knows there; `media`
# includes the export worker. `release` builds everything in Release the way it
# is shipped, runs all tests, proves that a changed Game Capture payload is
# refused, and stages and checks the package. Tests that need a GPU, a desktop
# or SHARD_SCENARIOS=1 report themselves as skipped without it.
#
# Full logs go to ignored tmp/verify/<run>/; summary.json records results. On a
# build machine (CI is set) the output is shown as it comes, because the logs
# are lost when a run is stopped there.
param(
  [string[]]$Scope = @(),
  [switch]$Plan,
  [ValidateSet("Debug", "Release")]
  [string]$Config = ""
)
$ErrorActionPreference = "Stop"

$root = Split-Path $PSScriptRoot -Parent
# powershell -File passes "core,shared" as one string.
$Scope = @($Scope | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
if ($Scope.Count -eq 0) { $Scope = @("core", "shared", "ui") }
$allowed = @("core", "shared", "media", "ui", "release")
foreach ($s in $Scope) {
  if ($allowed -notcontains $s) { Write-Error "Usage: scripts/verify.ps1 [-Scope $($allowed -join ',')] [-Plan]"; exit 2 }
}
$release = $Scope -contains "release"
if (-not $Config) { $Config = if ($release) { "Release" } else { "Debug" } }

$steps = [System.Collections.Generic.List[object]]::new()
function Add-Step([string]$id, [string]$script, [string[]]$arguments) {
  $steps.Add([pscustomobject]@{ id = $id; exe = "powershell"
      args = @("-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File", (Join-Path $PSScriptRoot $script)) + $arguments })
}

if ($release) {
  $main = (& git -C $root worktree list --porcelain | Select-Object -First 1) -replace '^worktree ', ''
  $deps = if ($env:SHARD_DEPS_ROOT) { $env:SHARD_DEPS_ROOT } elseif ($main) { $main } else { $root }
  $packaged = "SHARD_UI_USE_SOURCE_ASSETS=OFF"
  if (Test-Path (Join-Path $deps "vcpkg_installed/x64-windows")) {
    Add-Step "build" "dev.ps1" @("-Config", $Config, "-Reconfigure", "-Define", $packaged)
  } else {
    # A fresh clone: fetch the pinned dependencies first.
    Add-Step "build" "build.ps1" @("-Config", $Config, "-Define", $packaged)
  }
  Add-Step "tests" "dev.ps1" @("-Config", $Config, "-Test", ".")
  Add-Step "test-verify-payload" "test-verify-payload.ps1" @()
  if ($Config -eq "Release") {
    Add-Step "package" "package.ps1" @("-StageOnly")
    Add-Step "test-package" "test-package.ps1" @()
  }
} else {
  # media also holds the fixtures the export tests use, so both go together.
  $parts = @{ core = @("core"); shared = @("shared"); media = @("media", "export"); ui = @("ui") }
  foreach ($s in $Scope) {
    foreach ($part in $parts[$s]) {
      Add-Step $part "dev.ps1" @("-Config", $Config, "-Target", "$part/all", "-Test", ".", "-TestDir", $part)
    }
  }
}

Write-Host "Verification: $($Scope -join ', ') ($Config)"
if ($Plan) {
  foreach ($s in $steps) { Write-Host "  $($s.id): $($s.exe) $($s.args -join ' ')" }
  exit 0
}

$verifyRoot = Join-Path $root "tmp/verify"
$runName = "{0}-{1}" -f (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH-mm-ss-fffZ"), $PID
$logDir = Join-Path $verifyRoot $runName
New-Item -ItemType Directory -Force $logDir | Out-Null
$summaryPath = Join-Path $logDir "summary.json"
$results = [System.Collections.Generic.List[object]]::new()
Write-Host "Logs: $logDir"

foreach ($step in $steps) {
  $log = Join-Path $logDir "$($step.id).log"
  $sw = [Diagnostics.Stopwatch]::StartNew()
  Write-Host "RUN  $($step.id)"
  $psi = [System.Diagnostics.ProcessStartInfo]::new()
  $psi.FileName = $step.exe
  # Windows PowerShell 5.1 (.NET Framework) has no ArgumentList; build a
  # quoted argument string instead.
  $quoted = foreach ($a in $step.args) {
    $text = [string]$a
    if ($text -eq "") { '""' }
    elseif ($text -notmatch '[\s"]') { $text }
    else { '"' + ($text -replace '"', '\"') + '"' }
  }
  $psi.Arguments = ($quoted -join ' ')
  $psi.WorkingDirectory = $root
  $psi.UseShellExecute = $false
  $psi.RedirectStandardOutput = $true
  $psi.RedirectStandardError = $true
  $proc = [System.Diagnostics.Process]::Start($psi)
  $stderrTask = $proc.StandardError.ReadToEndAsync()
  $text = [System.Text.StringBuilder]::new()
  while ($null -ne ($line = $proc.StandardOutput.ReadLine())) {
    [void]$text.AppendLine($line)
    if ($env:CI) { Write-Host $line }
  }
  $proc.WaitForExit()
  $output = $text.ToString() + $stderrTask.Result
  Set-Content -LiteralPath $log -Value $output -Encoding utf8
  $sw.Stop()
  $seconds = [math]::Round($sw.Elapsed.TotalSeconds, 1)
  $results.Add([pscustomobject]@{ step = $step.id; code = $proc.ExitCode; seconds = $seconds; log = $log })
  $summary = [pscustomobject]@{ schemaVersion = 1; status = if ($proc.ExitCode -eq 0) { "running" } else { "failed" }; scopes = $Scope; results = $results }
  $summary | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $summaryPath -Encoding utf8
  if ($proc.ExitCode -ne 0) {
    Write-Host "FAIL $($step.id) ($seconds s). Full log: $log"
    ($output -split "`r?`n" | Select-Object -Last 20) | ForEach-Object { Write-Host $_ }
    exit 1
  }
  Write-Host "PASS $($step.id) ($seconds s)"
}
$summary = [pscustomobject]@{ schemaVersion = 1; status = "passed"; scopes = $Scope; results = $results }
$summary | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $summaryPath -Encoding utf8
Write-Host "PASS $($results.Count) checks. Verification complete; no broader checks implied."
