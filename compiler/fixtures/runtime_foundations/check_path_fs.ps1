<#
Runtime Foundations t4 — std.path / std.fs language-fixture gate (contract
docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md sections 5 / 12.4 PA / 12.5 F).

Usage (repository root):
  powershell -NoProfile -ExecutionPolicy Bypass -File `
      compiler\fixtures\runtime_foundations\check_path_fs.ps1 `
      -Stage1 <candidate.jbc> [-Jadeer <jadeer.exe>]

Checks:
  * positive fixtures: exact stdout text (after CRLF -> LF normalization)
    produced by the NEW compiler image (JADEER_STAGE1 = -Stage1); the path
    fixtures are self-checking and print "ok" lines, so the expected text
    is identical on Windows and POSIX
  * runtime-error fixtures: exit 1 and the exact `Uncaught Host*: ...`
    first stderr line (Host errors are uncatchable in native v1); the
    unsupported-shape fixtures use Windows shapes (the supported gate
    platform is Windows, per contract 5.5/12.1)
  * compile-time negative fixtures: `jadeer check --json` exit 4, ok=false,
    exact `line:column code` sequence
  * all work happens in a $env:TEMP scratch directory that is removed at
    the end; the repository tree is never used as a working directory
#>
param(
    [string]$Jadeer = '',
    [string]$Stage1 = ''
)
$ErrorActionPreference = 'Stop'
$script:Repo = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))
if (-not $Jadeer) { $Jadeer = Join-Path $script:Repo 'runtime-native\out\build\x64-Release\jadeer.exe' }
if (-not (Test-Path -LiteralPath $Jadeer -PathType Leaf)) { Write-Host "jadeer.exe not found: $Jadeer"; exit 2 }
$script:JadeerPath = (Resolve-Path -LiteralPath $Jadeer).Path
if (-not $Stage1) {
    Write-Host 'path/fs fixtures need the NEW compiler image: pass -Stage1 <candidate.jbc>.'
    exit 2
}
if (-not (Test-Path -LiteralPath $Stage1 -PathType Leaf)) { Write-Host "candidate image not found: $Stage1"; exit 2 }
$script:Stage1Path = (Resolve-Path -LiteralPath $Stage1).Path
$script:Fixtures = Join-Path $PSScriptRoot 'path_fs'
$script:Pass = 0
$script:Fail = 0
function Report([bool]$Ok, [string]$Label) {
    if ($Ok) { $script:Pass++; Write-Host "[PASS] $Label" }
    else { $script:Fail++; Write-Host "[FAIL] $Label" -ForegroundColor Red }
}
function Norm-Text([byte[]]$bytes) {
    $s = [System.Text.Encoding]::UTF8.GetString($bytes)
    $s = $s -replace "`r`n", "`n"
    return $s.TrimEnd("`n")
}
function Invoke-Fixture([string]$Name, [string]$OutFile, [string]$ErrFile) {
    $fx = Join-Path $script:Fixtures $Name
    $line = '"' + $script:JadeerPath + '" run "' + $fx + '" > "' + $OutFile + '" 2> "' + $ErrFile + '"'
    cmd /c $line | Out-Null
    return $LASTEXITCODE
}

$script:Work = Join-Path $env:TEMP ("jadeer_rtf_path_fs_" + [guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Force -Path $script:Work | Out-Null
$script:Work = (Resolve-Path -LiteralPath $script:Work).Path
$env:JADEER_STAGE1 = $script:Stage1Path
try {

# ---------------------------------------------------------------- positives
$expected = [ordered]@{}
$expected['path_pos_basic.jde'] = 'path_pos_basic: ok'
$expected['path_pos_join_relative.jde'] = 'path_pos_join_relative: ok'
$expected['fs_pos_temp.jde'] = 'fs_pos_temp: ok'
$expected['fs_pos_walk_copy.jde'] = 'fs_pos_walk_copy: ok'
$expected['fs_pos_defaults.jde'] = 'fs_pos_defaults: ok'
foreach ($name in @($expected.Keys)) {
    $outF = Join-Path $script:Work ('out_' + $name + '.bin')
    $errF = Join-Path $script:Work ('err_' + $name + '.bin')
    $code = Invoke-Fixture $name $outF $errF
    $outText = Norm-Text ([IO.File]::ReadAllBytes($outF))
    $errText = [Text.Encoding]::UTF8.GetString([IO.File]::ReadAllBytes($errF))
    $ok = ($code -eq 0) -and ($outText -ceq $expected[$name]) -and ($errText.Length -eq 0)
    Report $ok "positive $name (exit $code)"
    if (-not $ok) {
        Write-Host '--- expected:'
        Write-Host $expected[$name]
        Write-Host '--- actual stdout:'
        Write-Host $outText
        Write-Host ('--- stderr: ' + $errText)
    }
}

# ------------------------------------------------- walk boundary ACL (t7 R-F1 / t11 R-F1b)
# Contract 5.9: a directory entry at depth == max_depth is emitted but NOT
# descended.  Therefore neither shape below may fail walk(root, max_depth):
#   b: ListDirectory denied -> enumerable entry, but listing b fails;
#   c: ReadAttributes denied -> enumerable from the parent but NOT openable
#      ("C:\System Volume Information" shape, R-F1b) -> the identity probe
#      must not run for a boundary-depth directory.
# Only max_depth+1 (where the directory has to be listed / its identity
# resolved) is HostIO.  Run the shared language fixture at depths 0, 1, 2, -1.
$aclRoot = Join-Path $script:Work 'walk_acl_root'
New-Item -ItemType Directory -Force -Path (Join-Path $aclRoot 'a\sub'), (Join-Path $aclRoot 'b'), (Join-Path $aclRoot 'c') | Out-Null
Set-Content -LiteralPath (Join-Path $aclRoot 'f.txt') -Value 'x'
Set-Content -LiteralPath (Join-Path $aclRoot 'a\x') -Value 'x'
Set-Content -LiteralPath (Join-Path $aclRoot 'a\sub\deep.txt') -Value 'x'
Set-Content -LiteralPath (Join-Path $aclRoot 'b\y') -Value 'x'
Set-Content -LiteralPath (Join-Path $aclRoot 'c\y') -Value 'x'
$aclB = Join-Path $aclRoot 'b'
$aclC = Join-Path $aclRoot 'c'
$me = [System.Security.Principal.WindowsIdentity]::GetCurrent().Name
$denyRule = [System.Security.AccessControl.FileSystemAccessRule]::new($me, [System.Security.AccessControl.FileSystemRights]::ListDirectory, ([System.Security.AccessControl.InheritanceFlags]::ContainerInherit -bor [System.Security.AccessControl.InheritanceFlags]::ObjectInherit), [System.Security.AccessControl.PropagationFlags]::None, [System.Security.AccessControl.AccessControlType]::Deny)
$acl = Get-Acl -LiteralPath $aclB
$acl.AddAccessRule($denyRule)
Set-Acl -LiteralPath $aclB -AclObject $acl
$denyReadAttributes = [System.Security.AccessControl.FileSystemAccessRule]::new($me, [System.Security.AccessControl.FileSystemRights]::ReadAttributes, ([System.Security.AccessControl.InheritanceFlags]::ContainerInherit -bor [System.Security.AccessControl.InheritanceFlags]::ObjectInherit), [System.Security.AccessControl.PropagationFlags]::None, [System.Security.AccessControl.AccessControlType]::Deny)
$acl = Get-Acl -LiteralPath $aclC
$acl.AddAccessRule($denyReadAttributes)
Set-Acl -LiteralPath $aclC -AclObject $acl
$env:JADEER_RTF_WALK_ROOT = $aclRoot
$walkCases = @()
$walkCases += ,@('0', 0, '[]', '')
$walkCases += ,@('1', 0, '["a","b","c","f.txt"]', '')
$walkCases += ,@('2', 1, '', 'Uncaught HostIO: fs.walk: io')
$walkCases += ,@('-1', 1, '', 'Uncaught HostIO: fs.walk: io')
foreach ($wc in $walkCases) {
    $env:JADEER_RTF_WALK_DEPTH = $wc[0]
    $outF = Join-Path $script:Work ('walk_bound_' + $wc[0] + '.out')
    $errF = Join-Path $script:Work ('walk_bound_' + $wc[0] + '.err')
    $fx = Join-Path $script:Fixtures 'fs_walk_boundary.jde'
    $line = '"' + $script:JadeerPath + '" run "' + $fx + '" > "' + $outF + '" 2> "' + $errF + '"'
    cmd /c $line | Out-Null
    $code = $LASTEXITCODE
    $outText = Norm-Text ([IO.File]::ReadAllBytes($outF))
    $errText = [Text.Encoding]::UTF8.GetString([IO.File]::ReadAllBytes($errF))
    $firstLine = ($errText -split "`r?`n")[0]
    $ok = ($code -eq [int]$wc[1]) -and ($outText -ceq $wc[2]) -and ($firstLine -ceq $wc[3])
    Report $ok ("walk-boundary depth " + $wc[0] + " (exit $code)")
    if (-not $ok) {
        Write-Host ('---- depth ' + $wc[0] + ' expect exit=' + $wc[1] + ' out=[' + $wc[2] + '] err=[' + $wc[3] + ']')
        Write-Host ('---- got exit=' + $code + ' out=[' + $outText + '] err=[' + $firstLine + ']')
    }
}
Remove-Item Env:JADEER_RTF_WALK_ROOT -ErrorAction SilentlyContinue
Remove-Item Env:JADEER_RTF_WALK_DEPTH -ErrorAction SilentlyContinue
$acl = Get-Acl -LiteralPath $aclB
foreach ($r in @($acl.Access)) { if ($r.AccessControlType -eq 'Deny') { [void]$acl.RemoveAccessRule($r) } }
Set-Acl -LiteralPath $aclB -AclObject $acl
$acl = Get-Acl -LiteralPath $aclC
foreach ($r in @($acl.Access)) { if ($r.AccessControlType -eq 'Deny') { [void]$acl.RemoveAccessRule($r) } }
Set-Acl -LiteralPath $aclC -AclObject $acl

# ---------------------------------------------------------------- run-time errors
# name -> (first stderr line, expected stdout)
$rte = [ordered]@{}
$rte['path_rte_normalize_unsupported.jde'] = @('Uncaught HostBadArg: path.normalize: bad-arg', '')
$rte['path_rte_relative_crossdrive.jde'] = @('Uncaught HostBadArg: path.relative: bad-arg', '')
$rte['path_rte_nul.jde'] = @('Uncaught HostBadArg: path.normalize: bad-arg', '')
$rte['fs_rte_walk_missing.jde'] = @('Uncaught HostNotFound: fs.walk: not-found', '')
$rte['fs_rte_walk_rootfile.jde'] = @('Uncaught HostBadArg: fs.walk: bad-arg', '')
$rte['fs_rte_walk_depth.jde'] = @('Uncaught HostBadArg: fs.walk: bad-arg', '')
$rte['fs_rte_copyfile_missing.jde'] = @('Uncaught HostNotFound: fs.copy_file: not-found', '')
$rte['fs_rte_copyfile_overwrite.jde'] = @('Uncaught HostBadArg: fs.copy_file: bad-arg', '')
$rte['fs_rte_copytree_containment.jde'] = @('Uncaught HostBadArg: fs.copy_tree: bad-arg', '')
$rte['fs_rte_temp_prefix.jde'] = @('Uncaught HostBadArg: fs.temp_file: bad-arg', '')
foreach ($name in @($rte.Keys)) {
    $outF = Join-Path $script:Work ('out_' + $name + '.bin')
    $errF = Join-Path $script:Work ('err_' + $name + '.bin')
    $code = Invoke-Fixture $name $outF $errF
    $outText = Norm-Text ([IO.File]::ReadAllBytes($outF))
    $errText = [Text.Encoding]::UTF8.GetString([IO.File]::ReadAllBytes($errF))
    $firstLine = ($errText -split "`r?`n")[0]
    $ok = ($code -eq 1) -and ($firstLine -ceq $rte[$name][0]) -and ($outText -ceq $rte[$name][1])
    Report $ok ("runtime-error $name (exit $code, '" + $rte[$name][0] + "')")
    if (-not $ok) {
        Write-Host ('---- expected first line: ' + $rte[$name][0])
        Write-Host ('---- actual first line  : ' + $firstLine)
        Write-Host ('---- stdout: [' + $outText + ']')
    }
}

# ---------------------------------------------------------------- compile-time negatives
$neg = [ordered]@{}
$neg['path_neg_import_unknown.jde'] = '2:33 UnresolvedImportName'
$neg['path_neg_import_wildcard.jde'] = '2:1 UnresolvedImportName'
$neg['path_neg_import_namespace.jde'] = '3:1 UnsupportedSemanticFeature(StdNamespace)'
$neg['path_neg_call_shapes.jde'] = '6:26 CallArgType | 7:20 CallArity | 8:21 CallArity | 9:21 CallArity'
$neg['fs_neg_call_shapes.jde'] = '3:58 UnresolvedImportName | 7:15 CallArity | 8:33 UnknownKeywordArgument | 8:50 UnknownKeywordArgument | 11:21 CallArgType'
foreach ($name in @($neg.Keys)) {
    $fxPath = Join-Path $script:Fixtures $name
    $jsonLines = @(& $script:JadeerPath check $fxPath --json 2>$null)
    $code = $LASTEXITCODE
    $got = ''
    $okFlag = $false
    try {
        $j = ($jsonLines | Select-Object -First 1) | ConvertFrom-Json
        $okFlag = ($j.ok -eq $false)
        $got = (@($j.diagnostics | ForEach-Object { "$($_.span.startLine):$($_.span.startColumn) $($_.code)" }) -join ' | ')
    } catch { }
    $ok = ($code -eq 4) -and $okFlag -and ($got -ceq $neg[$name])
    Report $ok "negative $name (exit $code)"
    if (-not $ok) { Write-Host "---- expected: $($neg[$name])"; Write-Host "---- actual  : $got (ok=$okFlag)" }
}

Write-Host ''
if ($script:Fail -eq 0) {
    Write-Host ("rtf_path_fs: PASS (" + $script:Pass + " checks)")
    exit 0
}
Write-Host ("rtf_path_fs: FAIL (" + $script:Fail + " failed, " + $script:Pass + " passed)")
exit 1
}
finally {
    Remove-Item -LiteralPath $script:Work -Recurse -Force -ErrorAction SilentlyContinue
}
