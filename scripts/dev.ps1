# Fast inner-loop build for development checkouts and git worktrees.
#
#   powershell -File scripts/dev.ps1                          # build everything (Release)
#   powershell -File scripts/dev.ps1 -Target shardcore        # one or more targets (comma separated)
#   powershell -File scripts/dev.ps1 -Target shard_tests -Test shard_tests
#   powershell -File scripts/dev.ps1 -Config Debug -Reconfigure
#
# Reuses vcpkg_installed, vendor/ffmpeg and vendor/velopack of the main
# checkout, so a worktree never rebuilds dependencies. Use scripts/build.ps1
# for a from-scratch build that installs them.
param(
  [ValidateSet("Release", "Debug")][string]$Config = "Release",
  [string[]]$Target = @(),
  # CTest regular expression; runs after a successful build.
  [string]$Test = "",
  # Only the tests of one part, for example "core" or "ui".
  [string]$TestDir = "",
  [switch]$Reconfigure,
  [string[]]$Define = @()
)
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent

# The first worktree in the list is the main checkout.
$deps = $env:SHARD_DEPS_ROOT
if (-not $deps) {
  $main = (& git -C $root worktree list --porcelain | Select-Object -First 1) -replace '^worktree ', ''
  $deps = if ($main) { $main } else { $root }
}
$deps = (Resolve-Path -LiteralPath $deps).Path
if (-not (Test-Path (Join-Path $deps "vcpkg_installed/x64-windows"))) {
  throw "No vcpkg_installed under $deps. Run scripts/build.ps1 there once."
}
if (-not $env:VCPKG_ROOT) { throw "VCPKG_ROOT is not set. It names the folder of a bootstrapped vcpkg." }
$vcpkg = $env:VCPKG_ROOT

if (-not $env:VSCMD_VER) {
  $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio/Installer/vswhere.exe"
  $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
  if (-not $vs) { throw "No Visual Studio installation with the C++ toolset found" }
  $env:PATH = "$(Split-Path $vswhere);$env:PATH"
  & cmd /d /s /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') { Set-Item -Path "env:$($matches[1])" -Value $matches[2] }
  }
}
# vcvars points VCPKG_ROOT at Visual Studio's own copy when it has one.
$env:VCPKG_ROOT = $vcpkg

$preset = "windows-$($Config.ToLower())"
$build = Join-Path $root "build/$preset"
if ($Reconfigure -or -not (Test-Path (Join-Path $build "build.ninja"))) {
  $configure = @("--preset", $preset, "-DSHARD_DEPS_ROOT=$($deps -replace '\\','/')",
    "-DVCPKG_INSTALLED_DIR=$($deps -replace '\\','/')/vcpkg_installed", "-DVCPKG_MANIFEST_INSTALL=OFF")
  $configure += $Define | ForEach-Object { "-D$_" }
  Push-Location $root
  try { & cmake @configure } finally { Pop-Location }
  if ($LASTEXITCODE) { exit $LASTEXITCODE }
}
$args2 = @("--build", $build)
$targets = @($Target | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
if ($targets) { $args2 += @("--target") + $targets }
& cmake @args2
if ($LASTEXITCODE) { exit $LASTEXITCODE }
if ($Test) {
  $tests = if ($TestDir) { Join-Path $build $TestDir } else { $build }
  & ctest --test-dir $tests --output-on-failure -R $Test
  exit $LASTEXITCODE
}
