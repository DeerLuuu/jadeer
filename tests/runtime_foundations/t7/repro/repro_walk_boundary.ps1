<#
t7 finding R-F1 reproducer: fs.walk descends into directories at depth == max_depth.

Contract docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md section 5.9:
  "深度可等于 max_depth 的目录条目被输出但不下降（因为其子项深度会超）。"
A directory entry at depth == max_depth must be emitted but NOT be listed.  The
implementation (runtime-native/src/rtf_fs_ext.c, walk_collect) uses
  may_descend = max_depth < 0 ? 1 : child_depth <= max_depth
so a directory at child_depth == max_depth IS listed; when that listing fails
(e.g. the directory denies FILE_LIST_DIRECTORY) the whole call fails with
HostIO although the contract requires a successful depth-limited result.

Steps (all scratch under %TEMP%; nothing in the repository is modified):
  1. build root/{a/{x,sub/deep.txt}, b/{y}, f.txt}; deny ListDirectory on b
     for the current user (FILE_READ_ATTRIBUTES stays allowed so the entry
     identity open during the parent listing succeeds);
  2. run repro/t7_walk.jde with T7_ROOT=root, T7_DEPTH in {0,1,2,-1};
  3. run repro/t7_walk_cdrive.jde (walk("C:\", 1)) and t7_listdir_cdrive.jde.
Expected (contract):   depth 0 -> []; depth 1 -> ["a","b","f.txt"] (exit 0);
                       depth 2 / -1 -> HostIO (b is legitimately descended).
Actual (build t6 attempt2 / current tree): depth 1 -> Uncaught HostIO: fs.walk: io.
#>
param(
    [string]$Jadeer = '',
    [string]$Stage1 = ''
)
$ErrorActionPreference = 'Stop'
$repo = (Get-Location).Path
$here = $PSScriptRoot
if (-not $Jadeer) { $Jadeer = Join-Path $repo 'build\t6-runtime-foundations\attempt2\release\Release\jadeer.exe' }
if (-not $Stage1) { $Stage1 = Join-Path $repo 'build\t6-runtime-foundations\attempt2\bootstrap\stage1.jbc' }
$root = Join-Path $env:TEMP 't7_review\walkroot'
if (Test-Path $root) {
    # remove a previous deny rule so the tree can be deleted/rebuilt
    $acl = Get-Acl (Join-Path $root 'b') -ErrorAction SilentlyContinue
    if ($acl) { foreach ($r in @($acl.Access)) { if ($r.AccessControlType -eq 'Deny') { [void]$acl.RemoveAccessRule($r) } }; Set-Acl (Join-Path $root 'b') $acl }
    Remove-Item $root -Recurse -Force
}
New-Item -ItemType Directory -Force -Path "$root\a\sub", "$root\b" | Out-Null
Set-Content "$root\f.txt" 'x'; Set-Content "$root\a\x" 'x'; Set-Content "$root\a\sub\deep.txt" 'x'; Set-Content "$root\b\y" 'x'
$me = [System.Security.Principal.WindowsIdentity]::GetCurrent().Name
$rule = [System.Security.AccessControl.FileSystemAccessRule]::new($me, [System.Security.AccessControl.FileSystemRights]::ListDirectory, ([System.Security.AccessControl.InheritanceFlags]::ContainerInherit -bor [System.Security.AccessControl.InheritanceFlags]::ObjectInherit), [System.Security.AccessControl.PropagationFlags]::None, [System.Security.AccessControl.AccessControlType]::Deny)
$acl = Get-Acl "$root\b"; $acl.AddAccessRule($rule); Set-Acl "$root\b" $acl
$env:T7_ROOT = $root
$fail = 0
foreach ($case in @(@('0', '[]'), @('1', '["a","b","f.txt"]'))) {
    $env:T7_DEPTH = $case[0]
    $o = & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $here 'run_probe.ps1') -Probe (Join-Path $here 't7_walk.jde') -Jadeer $Jadeer -Stage1 $Stage1 -Work "$env:TEMP\t7_review" 2>&1
    $exit = [int](($o | Select-String '^EXIT (\d+)').Matches[0].Groups[1].Value)
    $text = (($o | Select-Object -Skip 2) -join "`n")
    $ok = ($exit -eq 0) -and ($text.Contains($case[1]))
    if ($ok) { Write-Host "[PASS] walk(root, $($case[0])) -> $($case[1])" } else { $fail++; Write-Host "[FAIL] walk(root, $($case[0])): exit=$exit"; $o | ForEach-Object { Write-Host "    $_" } }
}
# cleanup the deny rule (leave the tree; it is under %TEMP%)
$acl = Get-Acl "$root\b"; foreach ($r in @($acl.Access)) { if ($r.AccessControlType -eq 'Deny') { [void]$acl.RemoveAccessRule($r) } }; Set-Acl "$root\b" $acl
Remove-Item Env:T7_ROOT, Env:T7_DEPTH -ErrorAction SilentlyContinue
Write-Host ''
if ($fail -eq 0) { Write-Host 'WALK_BOUNDARY: PASS'; exit 0 } else { Write-Host "WALK_BOUNDARY: FAIL ($fail)"; exit 1 }
