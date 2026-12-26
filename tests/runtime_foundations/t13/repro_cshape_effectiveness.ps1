<#
t13 finding R-F1c (LOW, test effectiveness) probe: shows that the directory `c`
shape used by test_walk_maxdepth_boundary / check_path_fs.ps1 (deny
FILE_READ_ATTRIBUTES for Everyone / the current user) does NOT make the
runtime's identity open fail when the caller owns the directory (owner-implicit
attribute read), so that case cannot distinguish the pre-/post-R-F1b listing
behaviour.  Run from the repository root; uses the t12 fresh Release build.
#>
param([string]$Jadeer = '', [string]$Stage1 = '')
$ErrorActionPreference = 'Stop'
$repo = (Get-Location).Path
if (-not $Jadeer) { $Jadeer = Join-Path $repo 'build\t6-runtime-foundations\release\Release\jadeer.exe' }
if (-not $Stage1) { $Stage1 = Join-Path $repo 'build\t6-runtime-foundations\attempt2\bootstrap\stage1.jbc' }
Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class T13OpenProbe {
  [DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)] public static extern SafeFileHandle CreateFileW(string name, uint access, uint share, IntPtr sa, uint disp, uint flags, IntPtr tmpl);
  public static string OpenReadAttributes(string path) { using (SafeFileHandle h = CreateFileW(path, 0x80u, 7u, IntPtr.Zero, 3u, 0x02000000u | 0x00200000u, IntPtr.Zero)) { return h.IsInvalid ? "FAIL err=" + Marshal.GetLastWin32Error() : "ok"; } }
}
'@
$root = Join-Path $env:TEMP ('t13_cshape_' + [guid]::NewGuid().ToString('N').Substring(0, 6))
$c = Join-Path $root 'c'; New-Item -ItemType Directory -Force -Path (Join-Path $c 'x') | Out-Null
"owner of fresh c: " + (Get-Acl $c).Owner
$everyone = New-Object System.Security.Principal.SecurityIdentifier('S-1-1-0')
$inh = [System.Security.AccessControl.InheritanceFlags]::ContainerInherit -bor [System.Security.AccessControl.InheritanceFlags]::ObjectInherit
$rule = New-Object System.Security.AccessControl.FileSystemAccessRule($everyone, [System.Security.AccessControl.FileSystemRights]::ReadAttributes, $inh, [System.Security.AccessControl.PropagationFlags]::None, [System.Security.AccessControl.AccessControlType]::Deny)
$acl = Get-Acl $c; $acl.AddAccessRule($rule); Set-Acl $c $acl
"[probe] Everyone-deny ReadAttributes on c -> CreateFileW(FILE_READ_ATTRIBUTES...): " + [T13OpenProbe]::OpenReadAttributes($c) + "   (FAIL = the test shape is effective; ok = inert for the owner)"
$env:T7_ROOT = $root
foreach ($d in '1', '2') {
  $env:T7_DEPTH = $d
  $o = & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $repo 'tests\runtime_foundations\t7\repro\run_probe.ps1') -Probe (Join-Path $repo 'tests\runtime_foundations\t7\repro\t7_walk.jde') -Jadeer $Jadeer -Stage1 $Stage1 -Work "$env:TEMP\t7_review" 2>&1
  "--- walk(root, $d) ---"; $o | Where-Object { "$_" -match '^EXIT|^\[|Uncaught' } | ForEach-Object { "    $_" }
}
Remove-Item Env:T7_ROOT, Env:T7_DEPTH -ErrorAction SilentlyContinue
$acl = Get-Acl $c; foreach ($r in @($acl.Access)) { if ($r.AccessControlType -eq 'Deny') { [void]$acl.RemoveAccessRule($r) } }; Set-Acl $c $acl
Remove-Item $root -Recurse -Force
