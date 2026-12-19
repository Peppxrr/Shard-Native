# Measures what Shard costs while it captures the screen: start time, memory,
# CPU and processes, once with its window open and once from the tray.
#
#   powershell -File scripts/benchmark-app.ps1 [-App build/windows-release/ui/shard.exe]
#                                              [-Seconds 10] [-Json <file>]
#
# Takes about a minute. Runs with a data folder of its own in %TEMP%, so it
# leaves settings, clips and an installed Shard alone, and stops only what it
# started. The PC should have nothing else to do; compare medians of several
# runs. Results go into docs/BENCHMARKS.md.
param([string]$App = "", [int]$Seconds = 10, [int]$Settle = 8, [string]$Json = "")
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
if (-not $App) { $App = Join-Path $root "build/windows-release/ui/shard.exe" }
$App = (Resolve-Path -LiteralPath $App).Path

Add-Type @"
using System; using System.Runtime.InteropServices;
public static class ShardWindows {
  delegate bool Each(IntPtr w, IntPtr p);
  [DllImport("user32.dll")] static extern bool EnumWindows(Each f, IntPtr p);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr w, out uint pid);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr w);
  public static bool Shows(uint pid) {
    bool found = false;
    EnumWindows((w, p) => { uint o; GetWindowThreadProcessId(w, out o); if (o == pid && IsWindowVisible(w)) found = true; return !found; }, IntPtr.Zero);
    return found;
  }
}
"@

# The process and everything below it.
function Get-Tree([int]$id) {
  $all = Get-CimInstance Win32_Process -Property ProcessId, ParentProcessId, Name, CreationDate
  $first = $all | Where-Object ProcessId -eq $id
  $tree = @($first)
  for ($i = 0; $i -lt $tree.Count; $i++) {
    # A process can only be the child of an older one; ids are used again.
    $tree += @($all | Where-Object { $_.ParentProcessId -eq $tree[$i].ProcessId -and $_.CreationDate -ge $tree[$i].CreationDate -and $_.ProcessId -ne $id })
  }
  return $tree
}
function Get-Cost($tree, [string]$name) {
  $p = @($tree | Where-Object { $_ -and $_.Name -eq $name } | ForEach-Object { Get-Process -Id $_.ProcessId -ErrorAction SilentlyContinue })
  [pscustomobject]@{
    count = $p.Count
    private = [math]::Round(($p | Measure-Object PrivateMemorySize64 -Sum).Sum / 1MB)
    working = [math]::Round(($p | Measure-Object WorkingSet64 -Sum).Sum / 1MB)
    cpu = ($p | ForEach-Object { $_.TotalProcessorTime.TotalSeconds } | Measure-Object -Sum).Sum
  }
}

$results = @()
foreach ($way in "window", "tray") {
  $data = Join-Path ([IO.Path]::GetTempPath()) ("shard-bench-" + [guid]::NewGuid().ToString("N"))
  New-Item -ItemType Directory $data | Out-Null
  $clips = (Join-Path $data "clips") -replace "\\", "/"
  Set-Content -LiteralPath (Join-Path $data "settings.json") -Encoding Ascii -Value (
    '{"storage":{"clipsDir":"' + $clips + '"},"capture":{"mode":"screen"},"app":{"minimizeToTray":false,"notificationStyle":"none"},"hotkeys":[]}')
  $life = $Settle + $Seconds + 12
  $arguments = "--user-data `"$data`" --no-activate --exit-after $life" + $(if ($way -eq "tray") { " --minimized" } else { "" })
  $clock = [Diagnostics.Stopwatch]::StartNew()
  $run = Start-Process -FilePath $App -ArgumentList $arguments -PassThru
  $null = $run.Handle # keeps the exit code
  try {
    $shown = $null
    while ($way -eq "window" -and $clock.Elapsed.TotalSeconds -lt 10 -and -not $run.HasExited) {
      if ([ShardWindows]::Shows($run.Id)) { $shown = $clock.ElapsedMilliseconds; break }
      Start-Sleep -Milliseconds 5
    }
    if ($way -eq "window" -and -not $shown) { throw "no window after 10 s" }
    Start-Sleep -Milliseconds ([math]::Max(0, $Settle * 1000 - $clock.ElapsedMilliseconds))
    $tree = Get-Tree $run.Id
    $ui = Get-Cost $tree "shard.exe"; $core = Get-Cost $tree "shardcore.exe"
    $measured = [Diagnostics.Stopwatch]::StartNew()
    Start-Sleep -Seconds $Seconds
    $ui2 = Get-Cost $tree "shard.exe"; $core2 = Get-Cost $tree "shardcore.exe"
    $time = $measured.Elapsed.TotalSeconds
    $results += [pscustomobject][ordered]@{
      way = $way; windowMs = $shown
      uiProcesses = $ui2.count; uiPrivateMB = $ui2.private; uiWorkingMB = $ui2.working
      uiCpuPct = [math]::Round(($ui2.cpu - $ui.cpu) / $time * 100, 2) # of one core
      coreProcesses = $core2.count; corePrivateMB = $core2.private; coreWorkingMB = $core2.working
      coreCpuPct = [math]::Round(($core2.cpu - $core.cpu) / $time * 100, 2)
    }
    if (-not $run.WaitForExit(30000)) { throw "Shard did not end by itself" }
    if ($run.ExitCode -ne 0) { throw "Shard ended with $($run.ExitCode)" }
  } finally {
    if (-not $run.HasExited) {
      foreach ($p in (Get-Tree $run.Id | Sort-Object CreationDate -Descending)) { Stop-Process -Id $p.ProcessId -Force -ErrorAction SilentlyContinue }
    }
    Remove-Item -LiteralPath $data -Recurse -Force -ErrorAction SilentlyContinue
  }
}
$results | Format-List
if ($Json) { $results | ConvertTo-Json | Set-Content -LiteralPath $Json -Encoding utf8 }
