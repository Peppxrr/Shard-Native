# Shard Native Windows build orchestrator.
#
#   powershell -File scripts/build.ps1                 # Release build (windows-release preset)
#   powershell -File scripts/build.ps1 -Config Debug   # Debug build
#   powershell -File scripts/build.ps1 -SkipDeps       # reuse vendor/ffmpeg + vendor/velopack
#
# Prerequisites: Visual Studio Build Tools with MSVC v143 + Windows SDK
# 10.0.26100.0, CMake 3.28+, Ninja, Git, VCPKG_ROOT pointing at a bootstrapped
# vcpkg checkout.
param(
  [ValidateSet("Release", "Debug")]
  [string]$Config = "Release",
  [switch]$SkipDeps,
  # CMake variables, for example SHARD_UI_USE_SOURCE_ASSETS=OFF for a package.
  [string[]]$Define = @()
)
$ErrorActionPreference = "Stop"

$root = Split-Path $PSScriptRoot -Parent
$preset = if ($Config -eq "Release") { "windows-release" } else { "windows-debug" }

if (-not $env:VCPKG_ROOT) {
  throw "VCPKG_ROOT is not set. Clone and bootstrap vcpkg, then set VCPKG_ROOT (see docs/DEPENDENCIES.md)."
}
if (-not (Test-Path (Join-Path $env:VCPKG_ROOT "scripts/buildsystems/vcpkg.cmake"))) {
  throw "vcpkg toolchain not found under VCPKG_ROOT=$env:VCPKG_ROOT"
}

if (-not $SkipDeps) {
  & (Join-Path $PSScriptRoot "fetch-deps.ps1")
}

# Locate the Visual Studio installation with the C++ toolset and enter its
# developer environment so Ninja finds cl.exe / rc.exe / link.exe.
$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio/Installer/vswhere.exe"
if (-not (Test-Path $vswhere)) { throw "vswhere.exe not found; install Visual Studio Build Tools with Desktop development with C++" }
$vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsPath) { throw "No Visual Studio installation with MSVC v143 found" }
$vcvars = Join-Path $vsPath "VC/Auxiliary/Build/vcvars64.bat"
if (-not (Test-Path $vcvars)) { throw "vcvars64.bat not found under $vsPath" }

$vcpkgRoot = $env:VCPKG_ROOT
$definitions = ($Define | ForEach-Object { "`"-D$_`"" }) -join " "
$cmd = "`"$vcvars`" >nul && set `"VCPKG_ROOT=$vcpkgRoot`" && cd /d `"$root`" && cmake --preset $preset $definitions && cmake --build --preset $preset --parallel"
& cmd.exe /d /s /c $cmd
if ($LASTEXITCODE -ne 0) { throw "Build failed ($preset), exit code $LASTEXITCODE" }
Write-Host "==> Built Shard Native ($preset): build/$preset/core/shardcore.exe, ui/shard.exe, export/shard-export.exe"
