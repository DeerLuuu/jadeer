<#
.SYNOPSIS
    Jadeer 第三阶段自举驱动：编译 compiler/src/main.jde 得到 stage1.jbc，
    用 jadeer-vm 运行 stage1 得到 stage2.jbc，再得到 stage3.jbc，并比较 stage2/stage3 固定点。

.DESCRIPTION
    流水线（默认）：
      stage0 -> stage1 : 参考 CLI (runtime\target\debug\jadeer.exe) 解释执行 compiler/src，
                         以项目模式 --emit-jbc 产出 stage1.jbc。
                         （“阶段 0” = 当前 compiler/src 前端源码由参考解释器运行。）
      stage1 -> stage2 : jadeer-vm 运行 stage1.jbc，让它编译 compiler/src/main.jde，产出 stage2.jbc。
      stage2 -> stage3 : jadeer-vm 运行 stage2.jbc，产出 stage3.jbc。
      固定点           : 逐字节比较 stage2.jbc 与 stage3.jbc（SHA-256 + 长度 + 首个差异偏移）。

    本脚本只负责“驱动”：它不会修改任何源码，产物全部写入 -OutDir（默认 <repo>\build\selfhost）。
    编译失败时编译器自身仍可能以 0 退出（只打印 JBC: errors / skipped），因此每一步都会在运行前
    删除旧产物、运行后要求目标 .jbc 存在且非空，否则视为失败（退出码 1）。

    注意：编译器在运行期会按仓库相对路径读取 compiler/src/lexer/unicode_scalars.txt。
    自 2026-12-23（Unicode C′，见 docs/JADEER_UNICODE_RESOURCE_ADR.md）起，jadeer-vm.exe
    在真实文件缺失（not found）时会按算法合成该表（真实文件优先），因此不再必须在仓库根
    目录执行；本脚本仍以仓库根为当前工作目录（旧布局/真实文件优先，行为不变）。

.PARAMETER OutDir
    输出目录（放 stage1.jbc / stage2.jbc / stage3.jbc / *.log / fixpoint.txt）。
    默认 <repo>\build\selfhost；相对路径相对于启动脚本时的当前目录。

.PARAMETER StopAfter
    运行到哪个阶段：Stage1、Stage2、Stage3（默认）或 Compare（只比较 OutDir 里已有的
    stage2.jbc 与 stage3.jbc，不运行任何编译器）。

.PARAMETER Stage0Jbc
    可选的预构建“阶段 0 编译器镜像”。给出时跳过参考解释器步骤，改为用 jadeer-vm 运行它来产出
    stage1.jbc。不给时由参考 CLI 解释执行 compiler/src 产出 stage1.jbc。

.PARAMETER Stage1Jbc
    可选的已有 stage1.jbc（阶段 0 的编译产物）。给出时跳过 stage0->stage1，直接用它产出
    stage2.jbc。适合断点续跑；-StopAfter Stage1 时只校验该文件存在。

.PARAMETER Jadeer
    参考 CLI 路径。默认 runtime\target\debug\jadeer.exe（找得到 release 时也接受）。

.PARAMETER Vm
    jadeer-vm 路径。默认在 runtime-native\out\build\ 下探测已构建的 jadeer-vm.exe。

.PARAMETER OracleMaxSteps
    阶段 0（参考解释器）的步数预算，经环境变量 JADEER_MAX_STEPS 传入。
    默认 100000000000（1000 亿）；<= 0 表示不设置（参考 CLI 默认 10,000,000，全项目编译不够）。

.PARAMETER OracleMaxHeapObjects / OracleMaxHeapArrays / OracleMaxCallDepth
    阶段 0（参考解释器）的堆对象/数组数量与调用深度预算，通过 JADEER_MAX_HEAP_OBJECTS、
    JADEER_MAX_HEAP_ARRAYS、JADEER_MAX_CALL_DEPTH 传入。默认分别 20,000,000 / 20,000,000 /
    4096；<= 0 表示不设置（使用参考 CLI 默认值，1,000,000 对象可能不足以编译整个前端）。

.PARAMETER VmMaxSteps / VmMaxDepth / VmMaxStackSlots
    传给 jadeer-vm 的 --max-steps / --max-depth / --max-stack-slots 值。
    默认都是 unlimited（编译整个编译器需要远超 VM 默认的 10,000,000 步）。

.PARAMETER SkipCompare
    与 -StopAfter Stage3 同用时，产出 stage3.jbc 后不比较 stage2/stage3。

.EXAMPLE
    powershell -NoProfile -ExecutionPolicy Bypass -File scripts\selfhost-bootstrap.ps1

.EXAMPLE
    # 只产出 stage1.jbc（不运行 VM）
    .\scripts\selfhost-bootstrap.ps1 -StopAfter Stage1

.EXAMPLE
    # 复用上次的 stage1.jbc，继续跑到 stage3 并比较
    .\scripts\selfhost-bootstrap.ps1 -Stage1Jbc build\selfhost\stage1.jbc

.EXAMPLE
    # 只比较已有的 stage2.jbc / stage3.jbc
    .\scripts\selfhost-bootstrap.ps1 -StopAfter Compare
#>
#requires -Version 5.1
[CmdletBinding()]
param(
    [string]$OutDir = '',
    [ValidateSet('Stage1', 'Stage2', 'Stage3', 'Compare')]
    [string]$StopAfter = 'Stage3',
    [string]$Stage0Jbc = '',
    [string]$Stage1Jbc = '',
    [string]$Jadeer = '',
    [string]$Vm = '',
    [string]$BridgeVm = '',
    [string]$BridgeSeed = '',
    [long]$OracleMaxSteps = 100000000000,
    [long]$OracleMaxHeapObjects = 20000000,
    [long]$OracleMaxHeapArrays = 20000000,
    [long]$OracleMaxHeapDictionaries = 2000000,
    [long]$OracleMaxHeapSets = 1000000,
    [long]$OracleMaxCallDepth = 4096,
    [string]$VmMaxSteps = 'unlimited',
    [string]$VmMaxDepth = 'unlimited',
    [string]$VmMaxStackSlots = 'unlimited',
    [switch]$SkipCompare
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Continue'

$repoRoot = Split-Path -Parent $PSScriptRoot

function Resolve-ToolPath {
    param(
        [string]$Explicit,
        [string[]]$Candidates,
        [string]$What,
        [string]$Hint
    )
    if ($Explicit -ne '') {
        if (-not (Test-Path -LiteralPath $Explicit -PathType Leaf)) {
            throw "$What not found: $Explicit"
        }
        return (Resolve-Path -LiteralPath $Explicit).Path
    }
    foreach ($candidate in $Candidates) {
        if ($candidate -ne '' -and (Test-Path -LiteralPath $candidate -PathType Leaf)) {
            return (Resolve-Path -LiteralPath $candidate).Path
        }
    }
    throw "$What not found. $Hint"
}

function Get-FileSha256Hex {
    param([string]$Path)
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

# VM v3 bridge: the old (v2) compiler emits the new compiler source as a v2
# image (the .jbc v3 record layer is byte-identical to v2; only the version
# word and the trailing FNV-1a checksum differ).  Re-stamping the header turns
# that bridge image into the first v3 seed.  Every produced stage is asserted
# to be "JADEERBC" + version 3 before it is used.
$script:JbcStampTypeLoaded = $false
function Convert-JbcBridgeImageToV3 {
    param([string]$Path)
    if (-not $script:JbcStampTypeLoaded) {
        Add-Type -TypeDefinition @'
using System;
using System.IO;
public static class JadeerJbcV3BridgeStamp {
    public static bool Stamp(string path) {
        byte[] b = File.ReadAllBytes(path);
        if (b.Length < 32) throw new Exception("image too short: " + path);
        if (System.Text.Encoding.ASCII.GetString(b, 0, 8) != "JADEERBC")
            throw new Exception("bad .jbc magic: " + path);
        uint ver = BitConverter.ToUInt32(b, 8);
        if (ver == 3) return false;
        if (ver != 2)
            throw new Exception("bridge expected a v2 image, got v" + ver + ": " + path);
        Array.Copy(BitConverter.GetBytes((uint)3), 0, b, 8, 4);
        uint flags = BitConverter.ToUInt32(b, 12);
        if ((flags & 1u) != 0u) {
            int end = b.Length - 8;
            ulong h = 14695981039346656037UL;
            unchecked {
                for (int i = 0; i < end; i++) {
                    h ^= (ulong)b[i];
                    h *= 1099511628211UL;
                }
            }
            Array.Copy(BitConverter.GetBytes(h), 0, b, end, 8);
        }
        File.WriteAllBytes(path, b);
        return true;
    }
}
'@
        $script:JbcStampTypeLoaded = $true
    }
    $stamped = [JadeerJbcV3BridgeStamp]::Stamp($Path)
    if ($stamped) {
        Write-Host "  bridge: re-stamped v2 -> v3 (version word + FNV-1a checksum): $Path"
    }
}

function Assert-JbcV3 {
    param([string]$Path, [string]$Label)
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        throw "$Label missing: $Path"
    }
    $bytes = [System.IO.File]::ReadAllBytes($Path)
    if ($bytes.Length -lt 32) {
        throw "$Label is not a .jbc image (too short): $Path"
    }
    $magic = [System.Text.Encoding]::ASCII.GetString($bytes, 0, 8)
    $ver = [BitConverter]::ToUInt32($bytes, 8)
    if ($magic -ne 'JADEERBC' -or $ver -ne 3) {
        throw "$Label header is not .jbc v3 (magic=$magic version=$ver): $Path"
    }
    Write-Host "  header OK: JADEERBC v3 ($($bytes.Length) bytes) $Path"
}

function Show-LogText {
    param([string]$Path)
    if (Test-Path -LiteralPath $Path -PathType Leaf) {
        foreach ($line in (Get-Content -LiteralPath $Path -Encoding UTF8)) {
            Write-Host $line
        }
    }
}

# 运行一个“编译器镜像产出另一个镜像”的步骤。
# - 运行前删除旧的目标文件，避免失败时误用上次的残留产物；
# - 运行后要求 exit code 0 且目标文件存在、非空；
# - 输出写入日志并回显到控制台。
function Invoke-EmitStep {
    param(
        [string]$Label,
        [string]$Exe,
        [string[]]$Arguments,
        [string]$TargetPath,
        [string]$LogPath,
        [hashtable]$Environment = @{}
    )
    if (Test-Path -LiteralPath $TargetPath) {
        Remove-Item -LiteralPath $TargetPath -Force
    }
    Write-Host ''
    Write-Host "== $Label =="
    Write-Host "   $Exe"

    $saved = @{}
    foreach ($key in $Environment.Keys) {
        $saved[$key] = [Environment]::GetEnvironmentVariable($key)
        [Environment]::SetEnvironmentVariable($key, [string]$Environment[$key])
    }
    $exitCode = -1
    try {
        & $Exe @Arguments *> $LogPath
        $exitCode = $LASTEXITCODE
    }
    finally {
        foreach ($key in $Environment.Keys) {
            [Environment]::SetEnvironmentVariable($key, $saved[$key])
        }
    }

    Show-LogText -Path $LogPath

    $exists = Test-Path -LiteralPath $TargetPath -PathType Leaf
    $size = 0
    if ($exists) {
        $size = (Get-Item -LiteralPath $TargetPath).Length
    }
    if ($exitCode -ne 0 -or -not $exists -or $size -le 0) {
        $reason = "exit code $exitCode"
        if ($exitCode -eq 0 -and -not $exists) {
            $reason = 'no output image was written (compiler reported errors/skipped; see log above)'
        }
        elseif ($exitCode -eq 0 -and $exists -and $size -le 0) {
            $reason = 'output image is empty'
        }
        throw "$Label failed ($reason). Log: $LogPath"
    }
    Write-Host ("OK: $Label -> $TargetPath ($size bytes)")
}

# 参考 CLI 的 step 预算只支持经 JADEER_MAX_STEPS 放大。
function Get-OracleStepEnvironment {
    param([long]$MaxSteps)
    $envMap = @{}
    if ($MaxSteps -gt 0) {
        $envMap['JADEER_MAX_STEPS'] = [string]$MaxSteps
    }
    if ($OracleMaxHeapObjects -gt 0) {
        $envMap['JADEER_MAX_HEAP_OBJECTS'] = [string]$OracleMaxHeapObjects
    }
    if ($OracleMaxHeapArrays -gt 0) {
        $envMap['JADEER_MAX_HEAP_ARRAYS'] = [string]$OracleMaxHeapArrays
    }
    if ($OracleMaxHeapDictionaries -gt 0) {
        $envMap['JADEER_MAX_HEAP_DICTIONARIES'] = [string]$OracleMaxHeapDictionaries
    }
    if ($OracleMaxHeapSets -gt 0) {
        $envMap['JADEER_MAX_HEAP_SETS'] = [string]$OracleMaxHeapSets
    }
    if ($OracleMaxCallDepth -gt 0) {
        $envMap['JADEER_MAX_CALL_DEPTH'] = [string]$OracleMaxCallDepth
    }
    return $envMap
}

function Get-VmArguments {
    param(
        [string]$InputJbc,
        [string]$OutputJbc
    )
    # jadeer-vm <module.jbc> [options] [-- <program args>...]
    # -- 之后的参数经 j_process_set_args 注册，正好成为编译器 main() 里的 std.env.args()。
    return @(
        $InputJbc,
        '--entry', 'main',
        '--max-steps', $VmMaxSteps,
        '--max-depth', $VmMaxDepth,
        '--max-stack-slots', $VmMaxStackSlots,
        '--',
        'compiler/src/main.jde',
        '--emit-jbc', $OutputJbc,
        '--sema-root', 'compiler/src'
    )
}

function Compare-Fixpoint {
    param(
        [string]$Stage2,
        [string]$Stage3,
        [string]$OutputDir
    )
    if (-not (Test-Path -LiteralPath $Stage2 -PathType Leaf)) {
        throw "missing $Stage2 (run with -StopAfter Stage3 first)"
    }
    if (-not (Test-Path -LiteralPath $Stage3 -PathType Leaf)) {
        throw "missing $Stage3 (run with -StopAfter Stage3 first)"
    }
    $bytes2 = [System.IO.File]::ReadAllBytes($Stage2)
    $bytes3 = [System.IO.File]::ReadAllBytes($Stage3)
    $hash2 = Get-FileSha256Hex -Path $Stage2
    $hash3 = Get-FileSha256Hex -Path $Stage3
    $firstDiff = -1
    if ($bytes2.Length -ne $bytes3.Length) {
        $firstDiff = [Math]::Min($bytes2.Length, $bytes3.Length)
    }
    else {
        for ($i = 0; $i -lt $bytes2.Length; $i++) {
            if ($bytes2[$i] -ne $bytes3[$i]) {
                $firstDiff = $i
                break
            }
        }
    }
    $same = ($hash2 -eq $hash3) -and ($bytes2.Length -eq $bytes3.Length)
    $verdict = 'FALSE'
    if ($same) { $verdict = 'TRUE' }
    $report = @(
        "stage2.jbc bytes: $($bytes2.Length)"
        "stage2.jbc sha256: $hash2"
        "stage3.jbc bytes: $($bytes3.Length)"
        "stage3.jbc sha256: $hash3"
        "fixed_point: $verdict"
    )
    if (-not $same) {
        $report += "first_diff_offset: $firstDiff"
    }
    $reportPath = Join-Path $OutputDir 'fixpoint.txt'
    Set-Content -LiteralPath $reportPath -Value $report -Encoding UTF8
    Write-Host ''
    Write-Host '== fixpoint comparison (stage2.jbc vs stage3.jbc) =='
    foreach ($line in $report) {
        Write-Host "   $line"
    }
    Write-Host "   report: $reportPath"
    return $same
}

$outPath = $OutDir
if ($outPath -eq '') {
    $outPath = Join-Path $repoRoot 'build\selfhost'
}
elseif (-not [System.IO.Path]::IsPathRooted($outPath)) {
    $outPath = Join-Path (Get-Location).Path $outPath
}
if (-not (Test-Path -LiteralPath $outPath -PathType Container)) {
    New-Item -ItemType Directory -Path $outPath -Force | Out-Null
}
$outPath = (Resolve-Path -LiteralPath $outPath).Path

$stage1Path = Join-Path $outPath 'stage1.jbc'
$stage2Path = Join-Path $outPath 'stage2.jbc'
$stage3Path = Join-Path $outPath 'stage3.jbc'

Push-Location -LiteralPath $repoRoot
try {
    if ($StopAfter -eq 'Compare') {
        $fixed = Compare-Fixpoint -Stage2 $stage2Path -Stage3 $stage3Path -OutputDir $outPath
        if ($fixed) { exit 0 } else { exit 1 }
    }

    $needVm = ($StopAfter -ne 'Stage1') -or ($Stage0Jbc -ne '')
    $needOracle = ($Stage1Jbc -eq '') -and ($Stage0Jbc -eq '') -and ($BridgeVm -eq '') -and ($BridgeSeed -eq '')
    $vmPath = ''
    $jadeerPath = ''

    if ($needOracle) {
        $jadeerPath = Resolve-ToolPath -Explicit $Jadeer -What 'jadeer CLI' -Hint 'Build it with: cargo build --manifest-path runtime/Cargo.toml -p jadeer-cli' -Candidates @(
            (Join-Path $repoRoot 'runtime\target\debug\jadeer.exe'),
            (Join-Path $repoRoot 'runtime\target\release\jadeer.exe')
        )
    }
    if ($needVm) {
        $vmPath = Resolve-ToolPath -Explicit $Vm -What 'jadeer-vm' -Hint 'Build runtime-native (CMake target jadeer-vm) or pass -Vm <path-to-jadeer-vm.exe>' -Candidates @(
            (Join-Path $repoRoot 'runtime-native\out\build\x64-Debug\jadeer-vm.exe'),
            (Join-Path $repoRoot 'runtime-native\out\build\x64-Debug\Debug\jadeer-vm.exe'),
            (Join-Path $repoRoot 'runtime-native\out\build\x64-Release\jadeer-vm.exe'),
            (Join-Path $repoRoot 'runtime-native\out\build\x64-Release\Release\jadeer-vm.exe'),
            (Join-Path $repoRoot 'runtime-native\out\build\x64-Debug-host-builtins-independent\Debug\jadeer-vm.exe')
        )
    }

    # ---- stage0 -> stage1 --------------------------------------------------
    if ($Stage1Jbc -ne '') {
        if (-not (Test-Path -LiteralPath $Stage1Jbc -PathType Leaf)) {
            throw "-Stage1Jbc not found: $Stage1Jbc"
        }
        $stage1Path = (Resolve-Path -LiteralPath $Stage1Jbc).Path
        $stage1Size = (Get-Item -LiteralPath $stage1Path).Length
        if ($stage1Size -le 0) {
            throw "-Stage1Jbc is empty: $stage1Path"
        }
        Write-Host "reusing stage1: $stage1Path ($stage1Size bytes)"
    }
    else {
        if ($BridgeVm -ne '' -or $BridgeSeed -ne '') {
            if ($BridgeVm -eq '' -or $BridgeSeed -eq '') {
                throw "-BridgeVm and -BridgeSeed must be given together"
            }
            if (-not (Test-Path -LiteralPath $BridgeVm -PathType Leaf)) {
                throw "-BridgeVm not found: $BridgeVm"
            }
            if (-not (Test-Path -LiteralPath $BridgeSeed -PathType Leaf)) {
                throw "-BridgeSeed not found: $BridgeSeed"
            }
            $bridgeVmFull = (Resolve-Path -LiteralPath $BridgeVm).Path
            $bridgeSeedFull = (Resolve-Path -LiteralPath $BridgeSeed).Path
            $bridgeArgs = Get-VmArguments -InputJbc $bridgeSeedFull -OutputJbc $stage1Path
            Invoke-EmitStep -Label 'stage0 -> stage1 (bridge: old jadeer-vm runs the old v2 seed compiler)' -Exe $bridgeVmFull -Arguments $bridgeArgs -TargetPath $stage1Path -LogPath (Join-Path $outPath 'stage1.build.log')
            Convert-JbcBridgeImageToV3 -Path $stage1Path
        }
        elseif ($Stage0Jbc -ne '') {
            if (-not (Test-Path -LiteralPath $Stage0Jbc -PathType Leaf)) {
                throw "-Stage0Jbc not found: $Stage0Jbc"
            }
            $stage0Full = (Resolve-Path -LiteralPath $Stage0Jbc).Path
            $stage0Args = Get-VmArguments -InputJbc $stage0Full -OutputJbc $stage1Path
            Invoke-EmitStep -Label 'stage0 -> stage1 (jadeer-vm runs the supplied stage0 compiler image)' -Exe $vmPath -Arguments $stage0Args -TargetPath $stage1Path -LogPath (Join-Path $outPath 'stage1.build.log')
        }
        else {
            Write-Host 'NOTE: stage0 -> stage1 runs compiler/src under the reference interpreter (jadeer run).'
            Write-Host '      This is expected to be slow for the whole compiler; step budget is widened via JADEER_MAX_STEPS.'
            $oracleArgs = @(
                'run', 'compiler/src',
                '--',
                'compiler/src/main.jde',
                '--emit-jbc', $stage1Path,
                '--sema-root', 'compiler/src'
            )
            $oracleEnv = Get-OracleStepEnvironment -MaxSteps $OracleMaxSteps
            Invoke-EmitStep -Label 'stage0 -> stage1 (reference interpreter runs compiler/src)' -Exe $jadeerPath -Arguments $oracleArgs -TargetPath $stage1Path -LogPath (Join-Path $outPath 'stage1.build.log') -Environment $oracleEnv
        }
    }

    Assert-JbcV3 -Path $stage1Path -Label 'stage1'

    if ($StopAfter -eq 'Stage1') {
        Write-Host "done: $stage1Path"
        exit 0
    }

    # ---- stage1 -> stage2 --------------------------------------------------
    $stage1To2Args = Get-VmArguments -InputJbc $stage1Path -OutputJbc $stage2Path
    Invoke-EmitStep -Label 'stage1 -> stage2 (jadeer-vm runs stage1.jbc)' -Exe $vmPath -Arguments $stage1To2Args -TargetPath $stage2Path -LogPath (Join-Path $outPath 'stage2.build.log')
    Assert-JbcV3 -Path $stage2Path -Label 'stage2'

    if ($StopAfter -eq 'Stage2') {
        Write-Host "done: $stage2Path"
        exit 0
    }

    # ---- stage2 -> stage3 --------------------------------------------------
    $stage2To3Args = Get-VmArguments -InputJbc $stage2Path -OutputJbc $stage3Path
    Invoke-EmitStep -Label 'stage2 -> stage3 (jadeer-vm runs stage2.jbc)' -Exe $vmPath -Arguments $stage2To3Args -TargetPath $stage3Path -LogPath (Join-Path $outPath 'stage3.build.log')
    Assert-JbcV3 -Path $stage3Path -Label 'stage3'

    if ($SkipCompare) {
        Write-Host "done (comparison skipped): $stage3Path"
        exit 0
    }

    $isFixed = Compare-Fixpoint -Stage2 $stage2Path -Stage3 $stage3Path -OutputDir $outPath
    if ($isFixed) {
        Write-Host 'FIXED POINT reached: stage2.jbc and stage3.jbc are byte-identical.'
        exit 0
    }
    Write-Host 'FIXED POINT NOT reached: stage2.jbc and stage3.jbc differ.'
    exit 1
}
catch {
    Write-Host ''
    Write-Host ("ERROR: " + $_.Exception.Message)
    exit 1
}
finally {
    Pop-Location
}
