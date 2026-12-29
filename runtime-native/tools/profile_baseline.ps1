<#
.SYNOPSIS
VM v3 Phase 0 profiling baseline collection (default profile build and a
JADEER_VM_PROFILE_INST=OFF comparison build).

.DESCRIPTION
Measures, with the given Release build directory:
  1. the five vm_profile_bench.jde microbenchmarks (method call / function
     call / pure loop), each as its own jadeer-vm process so every run has
     its own VM-PROFILE and JADEER_GC_DEBUG=stats lines;
  2. the 10-workload Jadeer collections benchmark (S:\jadeer-libs\collections),
     compiled with the same build's jadeer CLI and run CollectionsIterations
     times;
  3. the compiler self-host stage1 -> stage2 step (once), when the stage1
     seed exists.

Every run records wall ms, peak working set, the full VM-PROFILE line, the
full GC stats line and the workload output.  The environment is pinned per
run: JADEER_VM_PROFILE=1, JADEER_GC_DEBUG=stats, all other JADEER_GC_* unset.

.PARAMETER BuildDir
Release build directory (default <repo>\build).  The executables are read
from <BuildDir>\Release\jadeer-vm.exe and jadeer.exe.

.PARAMETER Label
Sub-directory / label for this configuration (e.g. default, inst-off).

.PARAMETER OutDir
Output directory (default <BuildDir>\phase0_baseline\<Label>).

.PARAMETER MicroIters
Iterations per microbenchmark (default 3).

.PARAMETER CollectionsIterations
Iterations of the full collections benchmark (default 3).

.PARAMETER CollectionsRoot
Root of the Jadeer Collections library (default S:\jadeer-libs\collections).

.PARAMETER SelfhostSeed
Seed image for the stage1 -> stage2 compile (default <repo>\build\selfhost\stage1.jbc).

.EXAMPLE
pwsh runtime-native\tools\profile_baseline.ps1 -Label default
pwsh runtime-native\tools\profile_baseline.ps1 -Label inst-off -BuildDir build\phase0-profile-off
#>
[CmdletBinding()]
param(
    [string]$BuildDir = '',
    [string]$OutDir = '',
    [string]$Label = 'default',
    [int]$MicroIters = 3,
    [int]$CollectionsIterations = 3,
    [string]$CollectionsRoot = 'S:\jadeer-libs\collections',
    [string]$SelfhostSeed = '',
    [switch]$SkipCollections,
    [switch]$SkipSelfhost
)

$ErrorActionPreference = 'Stop'

$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if (-not $BuildDir) { $BuildDir = Join-Path $repo 'build' }
$BuildDir = (Resolve-Path $BuildDir).Path
if (-not $OutDir) { $OutDir = Join-Path $BuildDir ("phase0_baseline\$Label") }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$OutDir = (Resolve-Path $OutDir).Path

$vm = Join-Path $BuildDir 'Release\jadeer-vm.exe'
$jadeer = Join-Path $BuildDir 'Release\jadeer.exe'
foreach ($exe in @($vm, $jadeer)) {
    if (-not (Test-Path $exe)) { throw "missing executable: $exe" }
}
if (-not $SelfhostSeed) { $SelfhostSeed = Join-Path $repo 'build\selfhost\stage1.jbc' }

# ---- native peak working set (PROCESS_MEMORY_COUNTERS.PeakWorkingSetSize) ----
if (-not ('Phase0ProcMem' -as [type])) {
    Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class Phase0ProcMem {
  [StructLayout(LayoutKind.Sequential)] public struct PMC {
    public uint cb; public uint PageFaultCount;
    public UIntPtr PeakWorkingSetSize; public UIntPtr WorkingSetSize;
    public UIntPtr QuotaPeakPagedPoolUsage; public UIntPtr QuotaPagedPoolUsage;
    public UIntPtr QuotaPeakNonPagedPoolUsage; public UIntPtr QuotaNonPagedPoolUsage;
    public UIntPtr PagefileUsage; public UIntPtr PeakPagefileUsage;
  }
  [DllImport("psapi.dll", SetLastError=true)]
  public static extern bool GetProcessMemoryInfo(IntPtr h, out PMC c, uint cb);
  public static long PeakWs(IntPtr h) {
    PMC c; c.cb = (uint)Marshal.SizeOf(typeof(PMC));
    if (!GetProcessMemoryInfo(h, out c, c.cb)) return -1;
    return (long)c.PeakWorkingSetSize;
  }
}
"@
}

function ConvertTo-ArgString {
    param([string[]]$Arguments)
    $parts = foreach ($a in $Arguments) {
        if ($a -eq '') { '""' }
        elseif ($a -match '[\s"]') { '"' + ($a -replace '"', '\"') + '"' }
        else { $a }
    }
    return ($parts -join ' ')
}

function Invoke-Captured {
    param([string]$Exe, [string[]]$Arguments, [string]$WorkingDirectory)
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Exe
    $psi.Arguments = ConvertTo-ArgString $Arguments
    $psi.WorkingDirectory = $WorkingDirectory
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.UseShellExecute = $false
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $p = [System.Diagnostics.Process]::Start($psi)
    $outTask = $p.StandardOutput.ReadToEndAsync()
    $errTask = $p.StandardError.ReadToEndAsync()
    $p.WaitForExit()
    $sw.Stop()
    $peak = [Phase0ProcMem]::PeakWs($p.Handle)
    $result = [pscustomobject]@{
        ExitCode = $p.ExitCode
        StdOut   = $outTask.Result
        StdErr   = $errTask.Result
        WallMs   = [math]::Round($sw.Elapsed.TotalMilliseconds, 1)
        PeakWs   = $peak
    }
    $p.Dispose()
    return $result
}

function Get-Kv {
    param([string]$Line)
    $h = @{}
    foreach ($m in [regex]::Matches($Line, '([A-Za-z_][A-Za-z0-9_]*)=([^\s]+)')) {
        $h[$m.Groups[1].Value] = $m.Groups[2].Value
    }
    return $h
}

function Get-ProfileLine {
    param([string]$StdErr)
    foreach ($line in ($StdErr -split "`r?`n")) {
        if ($line.StartsWith('VM-PROFILE ')) { return $line }
    }
    return ''
}

function Get-GcLine {
    param([string]$StdErr)
    foreach ($line in ($StdErr -split "`r?`n")) {
        if ($line.StartsWith('jadeer_rt: gc ')) { return $line }
    }
    return ''
}

function Set-ProfileEnv {
    $env:JADEER_VM_PROFILE = '1'
    $env:JADEER_GC_DEBUG = 'stats'
    foreach ($n in 'JADEER_GC_DISABLE', 'JADEER_GC_THRESHOLD', 'JADEER_GC_BYTES') {
        Remove-Item "Env:$n" -ErrorAction SilentlyContinue
    }
}

function Clear-ProfileEnv {
    Remove-Item Env:JADEER_VM_PROFILE -ErrorAction SilentlyContinue
    Remove-Item Env:JADEER_GC_DEBUG -ErrorAction SilentlyContinue
}

$raw = New-Object System.Collections.Generic.List[string]
function Write-Raw {
    param([string]$Text)
    $raw.Add($Text)
}

$commonVmArgs = @('--max-steps', 'unlimited', '--max-depth', 'unlimited', '--max-stack-slots', 'unlimited')

$summary = New-Object System.Collections.Generic.List[string]
$summary.Add("label=$Label build=$BuildDir out=$OutDir date=$(Get-Date -Format o)")
$summary.Add("jadeer-vm sha256=$((Get-FileHash $vm -Algorithm SHA256).Hash.ToLower())")
$summary.Add("jadeer    sha256=$((Get-FileHash $jadeer -Algorithm SHA256).Hash.ToLower())")
$summary.Add('')

# ---- 1. microbenchmarks -----------------------------------------------------
$benchJde = Join-Path $PSScriptRoot 'vm_profile_bench.jde'
$benchJbc = Join-Path $OutDir 'vm_profile_bench.jbc'
$build = Invoke-Captured -Exe $jadeer -Arguments @('build', $benchJde, '-o', $benchJbc, '--sema-root', $PSScriptRoot) -WorkingDirectory $repo
Write-Raw "=== [build] vm_profile_bench.jde exit=$($build.ExitCode) wall_ms=$($build.WallMs)"
Write-Raw ($build.StdOut + $build.StdErr).TrimEnd()
if ($build.ExitCode -ne 0) { throw "microbenchmark compile failed: $($build.StdErr)" }

$benchmarks = @('bench_method_empty', 'bench_method_bump', 'bench_func_empty', 'bench_func_args', 'bench_loop_arith')
$microRows = New-Object System.Collections.Generic.List[object]

foreach ($bench in $benchmarks) {
    for ($it = 1; $it -le $MicroIters; $it++) {
        Set-ProfileEnv
        $r = Invoke-Captured -Exe $vm -Arguments (@($benchJbc, '--entry', "vm_profile_bench::$bench") + $commonVmArgs) -WorkingDirectory $repo
        Clear-ProfileEnv
        $prof = Get-ProfileLine $r.StdErr
        $gc = Get-GcLine $r.StdErr
        $kvP = Get-Kv $prof
        $kvG = Get-Kv $gc
        $rows = @($r.StdOut -split "`r?`n" | Where-Object { $_ -match '\|' })
        $cols = if ($rows.Count -gt 0) { $rows[0] -split '\|' } else { @('', '', '', '') }
        $row = [pscustomobject]@{
            bench = $bench; iter = $it; exit = $r.ExitCode; wall_ms = $r.WallMs; peak_ws = $r.PeakWs
            internal_ms = $cols[2]; checksum = $cols[3]
            instructions = $kvP['instructions']
            calls_bound = $kvP['calls_bound']; calls_function = $kvP['calls_function']
            bound_methods_materialized = $kvP['bound_methods_materialized']
            frames_fast_pushed = $kvP['frames_fast_pushed']; frames_slow_pushed = $kvP['frames_slow_pushed']
            frames_popped = $kvP['frames_popped']
            method_lookups = $kvP['method_lookups']; method_lookup_probes = $kvP['method_lookup_probes']
            frame_bind_mallocs = $kvP['frame_bind_mallocs']; frame_bind_malloc_bytes = $kvP['frame_bind_malloc_bytes']
            gc_collections = $kvG['collections']; gc_objects = $kvG['objects']; gc_bytes = $kvG['bytes']
            gc_live = $kvG['live']; gc_freed = $kvG['freed']; gc_reuse = $kvG['reuse']
            gc_mark_us = $kvG['mark_us']; gc_sweep_us = $kvG['sweep_us']; gc_buckets = $kvG['buckets']
        }
        $microRows.Add($row)
        Write-Raw "=== [micro] bench=$bench iter=$it exit=$($r.ExitCode) wall_ms=$($r.WallMs) peak_ws=$($r.PeakWs)"
        Write-Raw ('[stdout] ' + $r.StdOut.TrimEnd())
        Write-Raw ('[stderr] ' + ((($r.StdErr -split "`r?`n") | Where-Object { $_ -ne '' }) -join ' | '))
        if ($r.ExitCode -ne 0) { throw "microbenchmark $bench failed (exit $($r.ExitCode)): $($r.StdErr)" }
        if (-not $prof -or -not $gc) { throw "missing VM-PROFILE or GC line for ${bench}: $($r.StdErr)" }
    }
}
$microRows | Export-Csv -NoTypeInformation -Path (Join-Path $OutDir 'microbench_runs.csv')
foreach ($g in ($microRows | Group-Object bench)) {
    $ms = @($g.Group | ForEach-Object { [double]$_.internal_ms } | Sort-Object)
    $wall = @($g.Group | ForEach-Object { [double]$_.wall_ms } | Sort-Object)
    $first = $g.Group[0]
    $summary.Add(("microbench {0}: internal_ms=[{1}] median={2} | wall_ms=[{3}] median={4} | instructions={5} calls_bound={6} bound_methods_materialized={7} method_lookups={8} probes={9} frame_bind_mallocs={10} | gc collections={11} objects={12} bytes={13} freed={14} reuse={15} mark_us={16} sweep_us={17} buckets={18}" -f `
        $g.Name, ($ms -join ','), ($ms[[int][math]::Floor(($ms.Count - 1) / 2)]), ($wall -join ','), ($wall[[int][math]::Floor(($wall.Count - 1) / 2)]), `
        $first.instructions, $first.calls_bound, $first.bound_methods_materialized, $first.method_lookups, $first.method_lookup_probes, $first.frame_bind_mallocs, `
        $first.gc_collections, $first.gc_objects, $first.gc_bytes, $first.gc_freed, $first.gc_reuse, $first.gc_mark_us, $first.gc_sweep_us, $first.gc_buckets))
}
$summary.Add('')

# ---- 2. collections benchmark (Jadeer workload) ------------------------------
if (-not $SkipCollections) {
    $collJde = Join-Path $CollectionsRoot 'benchmarks\jadeer\collections_bench.jde'
    if (-not (Test-Path $collJde)) {
        Write-Warning "collections benchmark not found at $collJde - skipped"
        $summary.Add('collections: SKIPPED (source not found)')
    } else {
        $collJbc = Join-Path $OutDir 'collections_bench.jbc'
        $b = Invoke-Captured -Exe $jadeer -Arguments @('build', $collJde, '-o', $collJbc, '--sema-root', $CollectionsRoot) -WorkingDirectory $CollectionsRoot
        Write-Raw "=== [build] collections_bench.jde exit=$($b.ExitCode) wall_ms=$($b.WallMs)"
        Write-Raw ($b.StdOut + $b.StdErr).TrimEnd()
        if ($b.ExitCode -ne 0) { throw "collections compile failed: $($b.StdErr)" }
        $collRuns = New-Object System.Collections.Generic.List[object]
        $collRows = New-Object System.Collections.Generic.List[object]
        for ($it = 1; $it -le $CollectionsIterations; $it++) {
            Set-ProfileEnv
            $r = Invoke-Captured -Exe $vm -Arguments (@($collJbc) + $commonVmArgs) -WorkingDirectory $CollectionsRoot
            Clear-ProfileEnv
            $prof = Get-ProfileLine $r.StdErr
            $gc = Get-GcLine $r.StdErr
            $kvP = Get-Kv $prof
            $kvG = Get-Kv $gc
            $rows = @($r.StdOut -split "`r?`n" | Where-Object { $_ -match '\|' })
            foreach ($line in $rows) {
                $c = $line -split '\|'
                if ($c.Count -eq 4) {
                    $collRows.Add([pscustomobject]@{ run = $it; bench = $c[0]; ops = $c[1]; ms = $c[2]; checksum = $c[3] })
                }
            }
            $collRuns.Add([pscustomobject]@{
                    run = $it; exit = $r.ExitCode; wall_ms = $r.WallMs; peak_ws = $r.PeakWs
                    instructions = $kvP['instructions']; calls_bound = $kvP['calls_bound']; calls_function = $kvP['calls_function']
                    bound_methods_materialized = $kvP['bound_methods_materialized']
                    frames_fast_pushed = $kvP['frames_fast_pushed']; frames_slow_pushed = $kvP['frames_slow_pushed']; frames_popped = $kvP['frames_popped']
                    method_lookups = $kvP['method_lookups']; method_lookup_probes = $kvP['method_lookup_probes']; method_lookup_misses = $kvP['method_lookup_misses']
                    frame_bind_mallocs = $kvP['frame_bind_mallocs']; frame_bind_malloc_bytes = $kvP['frame_bind_malloc_bytes']
                    gc_collections = $kvG['collections']; gc_auto = $kvG['auto']; gc_objects = $kvG['objects']; gc_bytes = $kvG['bytes']
                    gc_live = $kvG['live']; gc_freed = $kvG['freed']; gc_reuse = $kvG['reuse']
                    gc_mark_us = $kvG['mark_us']; gc_sweep_us = $kvG['sweep_us']; gc_buckets = $kvG['buckets']
                    gc_max_pause_ms = $kvG['max_pause_ms']; gc_total_pause_ms = $kvG['total_pause_ms']
                    gc_threshold = $kvG['threshold']; gc_threshold_bytes = $kvG['threshold_bytes']
                })
            Write-Raw "=== [collections] run=$it exit=$($r.ExitCode) wall_ms=$($r.WallMs) peak_ws=$($r.PeakWs)"
            Write-Raw ('[stdout] ' + ($rows -join ' | '))
            Write-Raw ('[stderr] ' + ((($r.StdErr -split "`r?`n") | Where-Object { $_ -ne '' }) -join ' | '))
            if ($r.ExitCode -ne 0) { throw "collections run $it failed (exit $($r.ExitCode)): $($r.StdErr)" }
        }
        $collRuns | Export-Csv -NoTypeInformation -Path (Join-Path $OutDir 'collections_runs.csv')
        $collRows | Export-Csv -NoTypeInformation -Path (Join-Path $OutDir 'collections_rows.csv')
        $summary.Add('collections runs:')
        foreach ($cr in $collRuns) {
            $summary.Add(("  run {0}: wall_ms={1} peak_ws={2} instructions={3} calls_bound={4} calls_function={5} bound_methods_materialized={6} method_lookups={7} probes={8} misses={9} frame_bind_mallocs={10} | gc collections={11} auto={12} objects={13} bytes={14} live={15} freed={16} reuse={17} mark_us={18} sweep_us={19} buckets={20} max_pause_ms={21} total_pause_ms={22}" -f `
                $cr.run, $cr.wall_ms, $cr.peak_ws, $cr.instructions, $cr.calls_bound, $cr.calls_function, $cr.bound_methods_materialized, $cr.method_lookups, $cr.method_lookup_probes, $cr.method_lookup_misses, $cr.frame_bind_mallocs, `
                $cr.gc_collections, $cr.gc_auto, $cr.gc_objects, $cr.gc_bytes, $cr.gc_live, $cr.gc_freed, $cr.gc_reuse, $cr.gc_mark_us, $cr.gc_sweep_us, $cr.gc_buckets, $cr.gc_max_pause_ms, $cr.gc_total_pause_ms))
        }
        $summary.Add('collections per-workload median ms (operations in parentheses):')
        foreach ($g in ($collRows | Group-Object bench)) {
            $ms = @($g.Group | ForEach-Object { [double]$_.ms } | Sort-Object)
            $med = $ms[[int][math]::Floor(($ms.Count - 1) / 2)]
            $summary.Add(("  {0} ({1} ops): ms=[{2}] median={3} checksum={4}" -f $g.Name, $g.Group[0].ops, ($ms -join ','), $med, $g.Group[0].checksum))
        }
        $summary.Add('')
    }
} else {
    $summary.Add('collections: skipped')
}

# ---- 3. compiler self-host stage1 -> stage2 ----------------------------------
if (-not $SkipSelfhost) {
    if (-not (Test-Path $SelfhostSeed)) {
        Write-Warning "selfhost seed not found at $SelfhostSeed - skipped"
        $summary.Add('selfhost: SKIPPED (seed not found)')
    } else {
        $stage2 = Join-Path $OutDir 'selfhost_stage2.jbc'
        $seedHash = (Get-FileHash $SelfhostSeed -Algorithm SHA256).Hash.ToLower()
        Set-ProfileEnv
        $r = Invoke-Captured -Exe $vm -Arguments (@($SelfhostSeed, '--entry', 'main') + $commonVmArgs + @('--', 'compiler/src/main.jde', '--emit-jbc', $stage2, '--sema-root', 'compiler/src')) -WorkingDirectory $repo
        Clear-ProfileEnv
        $prof = Get-ProfileLine $r.StdErr
        $gc = Get-GcLine $r.StdErr
        $kvP = Get-Kv $prof
        $kvG = Get-Kv $gc
        $outHash = if (Test-Path $stage2) { (Get-FileHash $stage2 -Algorithm SHA256).Hash.ToLower() } else { '' }
        $same = ($outHash -ne '') -and ($outHash -eq $seedHash)
        Write-Raw "=== [selfhost] exit=$($r.ExitCode) wall_ms=$($r.WallMs) peak_ws=$($r.PeakWs) seed_sha256=$seedHash out_sha256=$outHash match=$same"
        Write-Raw ('[stdout] ' + $r.StdOut.TrimEnd())
        Write-Raw ('[stderr] ' + ((($r.StdErr -split "`r?`n") | Where-Object { $_ -ne '' }) -join ' | '))
        $summary.Add(("selfhost stage1->stage2: exit={0} wall_ms={1} peak_ws={2} seed_sha256={3} out_sha256={4} match={5}" -f $r.ExitCode, $r.WallMs, $r.PeakWs, $seedHash, $outHash, $same))
        $summary.Add(("  instructions={0} calls_bound={1} calls_function={2} bound_methods_materialized={3} method_lookups={4} probes={5} misses={6} frame_bind_mallocs={7} | gc collections={8} auto={9} objects={10} bytes={11} live={12} freed={13} reuse={14} mark_us={15} sweep_us={16} buckets={17} max_pause_ms={18} total_pause_ms={19}" -f `
                $kvP['instructions'], $kvP['calls_bound'], $kvP['calls_function'], $kvP['bound_methods_materialized'], $kvP['method_lookups'], $kvP['method_lookup_probes'], $kvP['method_lookup_misses'], $kvP['frame_bind_mallocs'], `
                $kvG['collections'], $kvG['auto'], $kvG['objects'], $kvG['bytes'], $kvG['live'], $kvG['freed'], $kvG['reuse'], $kvG['mark_us'], $kvG['sweep_us'], $kvG['buckets'], $kvG['max_pause_ms'], $kvG['total_pause_ms']))
        if ($r.ExitCode -ne 0) { throw "selfhost compile failed (exit $($r.ExitCode)): $($r.StdErr)" }
    }
} else {
    $summary.Add('selfhost: skipped')
}

[System.IO.File]::WriteAllLines((Join-Path $OutDir 'raw.log'), $raw)
[System.IO.File]::WriteAllLines((Join-Path $OutDir 'summary.txt'), $summary)
Write-Host "wrote $OutDir\raw.log, summary.txt, microbench_runs.csv"
if (Test-Path (Join-Path $OutDir 'collections_runs.csv')) {
    Write-Host "wrote $OutDir\collections_runs.csv, collections_rows.csv"
}
