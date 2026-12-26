# t6 independent verification driver for the five Runtime Foundations std libraries.
# Runs the independent language-level cases in .\cases against a candidate compiler
# image (JADEER_STAGE1), checks exact exit codes / stderr first lines / diagnostic
# code sequences, compares std.random output against an independent Python reference
# and validates UTC timestamps of console log records.
#
# Usage (repository root, Windows PowerShell 5.1+):
#   powershell -NoProfile -ExecutionPolicy Bypass -File tests\runtime_foundations\t6\run_independent.ps1 `
#       -Jadeer build\t6-runtime-foundations\release\Release\jadeer.exe `
#       -Stage1 build\t6-runtime-foundations\bootstrap\stage1.jbc
#
# This script never modifies production sources; all scratch lives under %TEMP%.
param(
    [string]$Jadeer = '',
    [string]$Stage1 = '',
    [string]$Helper = '',
    [string]$EnvHelper = '',
    [string]$EvidenceDir = '',
    [string]$Filter = '',
    [string]$Platform = ''
)
$ErrorActionPreference = 'Continue'
$script:T6 = $PSScriptRoot
$script:Repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
if (-not $Jadeer) { $Jadeer = Join-Path $script:Repo 'build\t6-runtime-foundations\release\Release\jadeer.exe' }
if (-not $Stage1) { $Stage1 = Join-Path $script:Repo 'build\t6-runtime-foundations\bootstrap\stage1.jbc' }
if (-not $Helper) {
    $cand = Join-Path $script:Repo 'build\t6-runtime-foundations\release\Release\rtf_proc_helper.exe'
    if (-not (Test-Path -LiteralPath $cand)) { $cand = Join-Path $script:Repo 'build\t6-runtime-foundations\release\Release\rtf_proc_helper' }
    $Helper = $cand
}
if (-not $EnvHelper) { $EnvHelper = Join-Path $script:Repo 'build\t6-runtime-foundations\tools\t6_env_helper.exe' }
if (-not $EvidenceDir) { $EvidenceDir = Join-Path $PSScriptRoot 'evidence\independent' }
if (-not $Platform) { if ($env:OS -eq 'Windows_NT') { $Platform = 'windows' } else { $Platform = 'posix' } }
$script:Platform = $Platform
$script:Jadeer = (Resolve-Path -LiteralPath $Jadeer).Path
$script:Stage1 = (Resolve-Path -LiteralPath $Stage1).Path
$script:HelperPath = ''
if (Test-Path -LiteralPath $Helper) { $script:HelperPath = (Resolve-Path -LiteralPath $Helper).Path }
$script:EnvHelperPath = ''
if (Test-Path -LiteralPath $EnvHelper) { $script:EnvHelperPath = (Resolve-Path -LiteralPath $EnvHelper).Path }
$script:Cases = Join-Path $PSScriptRoot 'cases'
$script:RefPy = Join-Path $PSScriptRoot 'reference\random_ref.py'
New-Item -ItemType Directory -Force -Path $EvidenceDir | Out-Null
$script:EvidenceDir = (Resolve-Path -LiteralPath $EvidenceDir).Path

# ---- scratch workspace (all self-created; removed at the end) ----
$script:Work = Join-Path $env:TEMP ('jadeer_t6_' + [guid]::NewGuid().ToString('N').Substring(0, 10))
New-Item -ItemType Directory -Force -Path $script:Work | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $script:Work 'cwdsub') | Out-Null
$script:UnicodeDir = Join-Path $script:Work (([string][char]0x76EE) + [char]0x5F55 + ' ' + [char]0x6D4B + [char]0x8BD5)

# ---- prepared junction + hidden-attribute tree (fs_junction.jde) ----
$script:JuncOk = $false
$script:JuncRoot = Join-Path $script:Work 'juncroot'
$script:JuncLink = Join-Path $script:JuncRoot 'linkdir'
if ($Platform -eq 'windows') {
    $juncReal = Join-Path $script:JuncRoot 'real'
    New-Item -ItemType Directory -Force -Path $juncReal | Out-Null
    [IO.File]::WriteAllText((Join-Path $script:JuncRoot 'hidden.txt'), 'H')
    [IO.File]::WriteAllText((Join-Path $juncReal 'f1.txt'), 'F1')
    $mkl = 'mklink /J "' + $script:JuncLink + '" "' + $juncReal + '"'
    cmd /c $mkl *> $null
    if (Test-Path -LiteralPath $script:JuncLink) {
        $script:JuncOk = $true
        $att = 'attrib +h "' + (Join-Path $script:JuncRoot 'hidden.txt') + '"'
        cmd /c $att *> $null
    }
}
$env:JADEER_T6_JUNC_ROOT = $script:JuncRoot
$env:JADEER_T6_JUNC_DST = Join-Path $script:Work 'juncdst'

$env:JADEER_STAGE1 = $script:Stage1
if ($script:HelperPath) { $env:JADEER_T6_HELPER = $script:HelperPath }
if ($script:HelperPath) { $env:JADEER_T6_HELPER_DIR = Split-Path -Parent $script:HelperPath }
$env:JADEER_T6_HELPER_NAME = 'rtf_proc_helper'
if ($script:EnvHelperPath) { $env:JADEER_T6_ENV_HELPER = $script:EnvHelperPath }
$env:JADEER_T6_WORK = $script:Work
$env:JADEER_T6_MARK = 'hello' + [char]0x4E16 + [char]0x754C
$env:JADEER_T6_PARENT = 'parent-value'
$env:JADEER_T6_PLATFORM = $Platform

$script:Pass = 0
$script:Fail = 0
$script:Failures = New-Object System.Collections.ArrayList

function Save-Label([string]$Label) { return ($Label -replace '[^A-Za-z0-9_.-]', '_') }

function Invoke-Case([string]$Exe, [string]$Arguments, [string]$OutFile, [string]$ErrFile, [int]$TimeoutMs) {
    if (Test-Path -LiteralPath $OutFile) { Remove-Item -LiteralPath $OutFile -Force }
    if (Test-Path -LiteralPath $ErrFile) { Remove-Item -LiteralPath $ErrFile -Force }
    $p = Start-Process -FilePath $Exe -ArgumentList $Arguments -WorkingDirectory $script:Work `
        -RedirectStandardOutput $OutFile -RedirectStandardError $ErrFile -NoNewWindow -PassThru
    $null = $p.Handle
    if (-not $p.WaitForExit($TimeoutMs)) {
        try { $p.Kill() } catch { }
        return 124
    }
    $p.Refresh()
    if ($null -eq $p.ExitCode) {
        $p.WaitForExit()
        $p.Refresh()
    }
    if ($null -eq $p.ExitCode) { return -999 }
    return [int]$p.ExitCode
}

function Read-Norm([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path)) { return '' }
    $text = [IO.File]::ReadAllText($Path, [Text.Encoding]::UTF8)
    return ($text -replace "`r`n", "`n")
}

function Report-Case([string]$Name, [bool]$Ok, [string]$Detail) {
    if ($Ok) { $script:Pass++; Write-Host ("[PASS] " + $Name + " " + $Detail) }
    else {
        $script:Fail++
        [void]$script:Failures.Add($Name)
        Write-Host ("[FAIL] " + $Name + " " + $Detail) -ForegroundColor Red
    }
}

# ---- expected OK counts for positive cases (explicit, authored per case) ----
$positive = [ordered]@{}
$positive['json_core.jde'] = 215
$positive['json_limits.jde'] = 41
$positive['random_misc.jde'] = 38
$positive['log_core.jde'] = 35
$positive['log_handles.jde'] = 5
$positive['log_bulk.jde'] = 3
if ($Platform -eq 'windows') {
    $positive['proc_core.jde'] = 54
    $positive['path_core.jde'] = 132
    $positive['path_alias.jde'] = 9
    $positive['fs_core.jde'] = 46
    if ($script:JuncOk) { $positive['fs_junction.jde'] = 6 }
}

# ---- compile-time negative cases: exact diagnostic code sequence ----
$negCodes = [ordered]@{}
$negCodes['fs_neg_argtype.jde'] = 'CallArgType'
$negCodes['fs_neg_arity.jde'] = 'CallArity'
$negCodes['fs_neg_depth_type.jde'] = 'CallArgType'
$negCodes['fs_neg_import_unknown.jde'] = 'UnresolvedImportName'
$negCodes['fs_neg_keyword.jde'] = 'UnknownKeywordArgument'
$negCodes['json_neg_argtype.jde'] = 'CallArgType'
$negCodes['json_neg_arity.jde'] = 'CallArity'
$negCodes['json_neg_as.jde'] = 'InvalidTypeTest'
$negCodes['json_neg_import_namespace.jde'] = 'UnsupportedSemanticFeature(StdNamespace)'
$negCodes['json_neg_import_unknown.jde'] = 'UnresolvedImportName'
$negCodes['json_neg_import_wildcard.jde'] = 'UnresolvedImportName'
$negCodes['json_neg_istype.jde'] = 'InvalidTypeTest'
$negCodes['json_neg_kwarg.jde'] = 'UnknownKeywordArgument'
$negCodes['json_neg_len_any.jde'] = 'CallArgumentType'
$negCodes['json_neg_pretty_arity0.jde'] = 'CallArity'
$negCodes['log_neg_argtype_fields.jde'] = 'CallArgType'
$negCodes['log_neg_argtype_module.jde'] = 'CallArgType,CallArgType'
$negCodes['log_neg_arity.jde'] = 'CallArity'
$negCodes['log_neg_import_unknown.jde'] = 'UnresolvedImportName'
$negCodes['log_neg_keyword.jde'] = 'UnknownKeywordArgument,UnknownKeywordArgument'
$negCodes['path_neg_argtype.jde'] = 'CallArgType'
$negCodes['path_neg_arity.jde'] = 'CallArity'
$negCodes['path_neg_import_namespace.jde'] = 'UnsupportedSemanticFeature(StdNamespace)'
$negCodes['path_neg_import_unknown.jde'] = 'UnresolvedImportName'
$negCodes['path_neg_import_wildcard.jde'] = 'UnresolvedImportName'
$negCodes['path_neg_keyword.jde'] = 'UnknownKeywordArgument'
$negCodes['path_neg_relative_arity.jde'] = 'CallArity'
$negCodes['proc_neg_argtype.jde'] = 'CallArgType'
$negCodes['proc_neg_argv_elem.jde'] = 'CallArgType'
$negCodes['proc_neg_arity.jde'] = 'CallArity'
$negCodes['proc_neg_bytes_stdin_type.jde'] = 'CallArgType'
$negCodes['proc_neg_import_namespace.jde'] = 'UnsupportedSemanticFeature(StdNamespace)'
$negCodes['proc_neg_import_unknown.jde'] = 'UnresolvedImportName'
$negCodes['proc_neg_import_wildcard.jde'] = 'UnresolvedImportName'
$negCodes['proc_neg_kwarg.jde'] = 'UnknownKeywordArgument'
$negCodes['proc_neg_timeout_type.jde'] = 'CallArgType'
$negCodes['random_neg_argtype.jde'] = 'CallArgType'
$negCodes['random_neg_argtype_choice.jde'] = 'CallArgType'
$negCodes['random_neg_argtype_shuffle.jde'] = 'CallArgType'
$negCodes['random_neg_arity.jde'] = 'CallArity'
$negCodes['random_neg_import_unknown.jde'] = 'UnresolvedImportName'
$negCodes['random_neg_keyword.jde'] = 'UnknownKeywordArgument'

$summary = New-Object System.Collections.ArrayList
function Add-Summary([string]$Line) { [void]$summary.Add($Line); Write-Host $Line }

try {
    # ------------------------------------------------------------ positive cases
    foreach ($name in @($positive.Keys)) {
        if ($Filter -and ($name -notlike ('*' + $Filter + '*'))) { continue }
        $casePath = Join-Path $script:Cases $name
        $out = Join-Path $EvidenceDir ($name + '.out')
        $err = Join-Path $EvidenceDir ($name + '.err')
        $timeout = 240000
        if ($name -eq 'json_limits.jde') { $timeout = 600000 }
        if ($name -eq 'proc_core.jde') { $timeout = 600000 }
        if ($name -eq 'log_bulk.jde') { $timeout = 600000 }
        $code = Invoke-Case $script:Jadeer ('run "' + $casePath + '"') $out $err $timeout
        $stdout = (Read-Norm $out).TrimEnd("`n")
        $stderr = Read-Norm $err
        $lines = @($stdout -split "`n")
        $okLines = @($lines | Where-Object { $_ -like 'OK *' })
        $failLines = @($lines | Where-Object { $_ -like 'FAIL *' })
        $endsWithEnd = ($lines.Count -gt 0 -and $lines[$lines.Count - 1] -eq 'END')
        $ok = ($code -eq 0) -and ($failLines.Count -eq 0) -and ($okLines.Count -eq $positive[$name]) -and $endsWithEnd -and ($stderr.Trim().Length -eq 0)
        $detail = "(exit $code, OK $($okLines.Count)/$($positive[$name]), FAIL $($failLines.Count), stderr $($stderr.Length) bytes)"
        Report-Case ('positive ' + $name) $ok $detail
        Add-Summary ("positive $name : " + $(if ($ok) { 'PASS' } else { 'FAIL' }) + " $detail")
        if (-not $ok -and $failLines.Count -gt 0) { Add-Summary ('  failing checks: ' + (($failLines | Select-Object -First 6) -join ' | ')) }
    }

    # ------------------------------------------------------------ runtime errors
    if (-not $Filter -or ('rte' -like ('*' + $Filter + '*'))) {
        $rteFiles = Get-ChildItem -LiteralPath $script:Cases -Filter '*_rte_*.jde' | Sort-Object Name
        foreach ($f in $rteFiles) {
            $first = Get-Content -LiteralPath $f.FullName -Encoding UTF8 -TotalCount 1
            if ($first -notlike '# expect:*') { Report-Case ('rte ' + $f.Name) $false 'missing # expect header'; continue }
            $wantFirst = $first.Substring('# expect:'.Length).Trim()
            $semi = $wantFirst.IndexOf(' ; ')
            if ($semi -ge 0) { $wantFirst = $wantFirst.Substring(0, $semi).Trim() }
            $par = $wantFirst.IndexOf(" (")
            if ($par -ge 0) { $wantFirst = $wantFirst.Substring(0, $par).Trim() }
            $wantOut = ''
            if ($f.Name -eq 'log_rte_close_default.jde') { $wantOut = "1`n1" }
            $out = Join-Path $EvidenceDir ($f.Name + '.out')
            $err = Join-Path $EvidenceDir ($f.Name + '.err')
            $code = Invoke-Case $script:Jadeer ('run "' + $f.FullName + '"') $out $err 600000
            $stdout = (Read-Norm $out).TrimEnd("`n")
            $stderr = Read-Norm $err
            $firstGot = @($stderr -split "`n")[0]
            $ok = ($code -eq 1) -and ($firstGot -ceq $wantFirst) -and ($stdout -ceq $wantOut)
            Report-Case ('rte ' + $f.Name) $ok ("(exit $code, first '" + $firstGot + "', stdout '" + $stdout.Replace("`n", '\n') + "')")
            Add-Summary ("rte $($f.Name) : " + $(if ($ok) { 'PASS' } else { 'FAIL' }) + " exit=$code first='$firstGot'")
        }
    }

    # ------------------------------------------------------------ compile negatives
    foreach ($name in @($negCodes.Keys)) {
        if ($Filter -and ($name -notlike ('*' + $Filter + '*'))) { continue }
        $casePath = Join-Path $script:Cases $name
        $jsonOut = Join-Path $EvidenceDir ($name + '.check.json')
        $errOut = Join-Path $EvidenceDir ($name + '.check.err')
        $code = Invoke-Case $script:Jadeer ('check "' + $casePath + '" --json') $jsonOut $errOut 120000
        $jsonText = (Read-Norm $jsonOut).Trim()
        $okFlag = $false
        $got = 'PARSE_FAIL'
        try {
            $j = $jsonText | ConvertFrom-Json
            $okFlag = ($j.ok -eq $false)
            $got = (@($j.diagnostics | ForEach-Object { $_.code }) -join ',')
        } catch { }
        $ok = ($code -eq 4) -and $okFlag -and ($got -ceq $negCodes[$name])
        Report-Case ('negative ' + $name) $ok ("(exit $code, ok=$okFlag, codes '" + $got + "')")
        Add-Summary ("negative $name : " + $(if ($ok) { 'PASS' } else { 'FAIL' }) + " exit=$code codes='$got' want='" + $negCodes[$name] + "'")
    }

    # ------------------------------------------------------------ special: random vectors vs Python reference
    if (-not $Filter -or ('random' -like ('*' + $Filter + '*'))) {
        $refFile = Join-Path $EvidenceDir 'random-reference.txt'
        $refErr = Join-Path $EvidenceDir 'random-reference.err'
        $python = Get-Command python -ErrorAction SilentlyContinue
        if ($python) {
            $p = Start-Process -FilePath $python.Source -ArgumentList ('"' + $script:RefPy + '"') -RedirectStandardOutput $refFile -RedirectStandardError $refErr -NoNewWindow -PassThru
            $null = $p.Handle
            [void]$p.WaitForExit(60000)
            $p.Refresh()
            if ($null -eq $p.ExitCode) { $p.WaitForExit(); $p.Refresh() }
            $refCode = $p.ExitCode
        } else { $refCode = 127 }
        $out = Join-Path $EvidenceDir 'random_ind.jde.out'
        $err = Join-Path $EvidenceDir 'random_ind.jde.err'
        $code = Invoke-Case $script:Jadeer ('run "' + (Join-Path $script:Cases 'random_ind.jde') + '"') $out $err 240000
        $actualAll = (Read-Norm $out).TrimEnd("`n")
        $actualLines = @($actualAll -split "`n")
        $actualEndOk = ($actualLines.Count -gt 0 -and $actualLines[$actualLines.Count - 1] -eq 'END')
        $actual = (@($actualLines[0..($actualLines.Count - 2)]) -join "`n")
        $expected = (Read-Norm $refFile).TrimEnd("`n")
        $ok = ($refCode -eq 0) -and ($code -eq 0) -and $actualEndOk -and ($actual -ceq $expected) -and ((Read-Norm $err).Trim().Length -eq 0)
        Report-Case 'special random_ind vs independent Python reference' $ok ("(ref exit $refCode, jadeer exit $code, actual lines $(@($actual -split "`n").Count), ref lines $(@($expected -split "`n").Count))")
        Add-Summary ('special random_ind : ' + $(if ($ok) { 'PASS' } else { 'FAIL' }))
    }

    # ------------------------------------------------------------ special: console log records / UTC timestamps
    if (-not $Filter -or ('log' -like ('*' + $Filter + '*'))) {
        $tsRe = '^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{3}Z '
        $before = [DateTime]::UtcNow

        # log_default: default logger -> stderr, initial threshold info
        $out = Join-Path $EvidenceDir 'log_default.jde.out'
        $err = Join-Path $EvidenceDir 'log_default.jde.err'
        $code = Invoke-Case $script:Jadeer ('run "' + (Join-Path $script:Cases 'log_default.jde') + '"') $out $err 120000
        $so = @((Read-Norm $out).TrimEnd("`n") -split "`n")
        $se = @((Read-Norm $err).TrimEnd("`n") -split "`n")
        $ok = ($code -eq 0) -and ($so.Count -eq 2) -and ($so[0] -eq 'DEFAULT 1') -and ($so[1] -eq 'END') -and ($se.Count -eq 2)
        $tsOk = $true
        if ($se.Count -eq 2) {
            if ($se[0] -cnotmatch ($tsRe + 'INFO app: hello-default$')) { $ok = $false }
            if ($se[1] -cnotmatch ($tsRe + 'DEBUG app: shown-after-set-level$')) { $ok = $false }
            foreach ($line in $se) {
                if ($line -cmatch '^(\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{3})Z ') {
                    try {
                        $t = [DateTime]::ParseExact($Matches[1], "yyyy-MM-dd'T'HH:mm:ss.fff", [Globalization.CultureInfo]::InvariantCulture, [Globalization.DateTimeStyles]::AssumeUniversal -bor [Globalization.DateTimeStyles]::AdjustToUniversal)
                        if ([Math]::Abs(($t - $before).TotalSeconds) -gt 300) { $tsOk = $false }
                    } catch { $tsOk = $false }
                } else { $tsOk = $false }
            }
        } else { $tsOk = $false }
        if (-not $tsOk) { $ok = $false }
        $after = [DateTime]::UtcNow
        Report-Case 'special log_default stderr format+UTC window' $ok ("(exit $code, stderr lines $($se.Count), tsWindow [$($before.ToString('o')) .. $($after.ToString('o'))])")
        Add-Summary ('special log_default : ' + $(if ($ok) { 'PASS' } else { 'FAIL' }) + " exit=$code")
        if ($se.Count -gt 0) { Add-Summary ('  stderr[0]: ' + $se[0]) }

        # log_stdout: stdout sink keeps relative order with print and is one record + END
        $out = Join-Path $EvidenceDir 'log_stdout.jde.out'
        $err = Join-Path $EvidenceDir 'log_stdout.jde.err'
        $code = Invoke-Case $script:Jadeer ('run "' + (Join-Path $script:Cases 'log_stdout.jde') + '"') $out $err 120000
        $so = @((Read-Norm $out).TrimEnd("`n") -split "`n")
        $errText = (Read-Norm $err).Trim()
        $ok = ($code -eq 0) -and ($so.Count -eq 2) -and ($so[0] -cmatch ($tsRe + 'INFO outmod: hello-out$')) -and ($so[1] -eq 'END') -and ($errText.Length -eq 0)
        Report-Case 'special log_stdout sink format' $ok ("(exit $code, stdout lines $($so.Count))")
        Add-Summary ('special log_stdout : ' + $(if ($ok) { 'PASS' } else { 'FAIL' }) + " exit=$code")
        if ($so.Count -gt 0) { Add-Summary ('  stdout[0]: ' + $so[0]) }
    }

    Add-Summary ''
    Add-Summary ("TOTAL $($script:Pass + $script:Fail) PASS $($script:Pass) FAIL $($script:Fail)")
    if ($script:Fail -gt 0) { Add-Summary ('FAILED: ' + ($script:Failures -join ', ')) }
    [IO.File]::WriteAllLines((Join-Path $EvidenceDir 'summary.txt'), [string[]]$summary, (New-Object System.Text.UTF8Encoding($false)))
    if ($script:Fail -eq 0) { exit 0 } else { exit 1 }
}
finally {
    $script:Cases | Out-Null
    if ($script:JuncLink -and (Test-Path -LiteralPath $script:JuncLink)) {
        cmd /c ('rmdir "' + $script:JuncLink + '"') *> $null
    }
    if (Test-Path -LiteralPath $script:Work) { Remove-Item -LiteralPath $script:Work -Recurse -Force -ErrorAction SilentlyContinue }
}
