<#
t11 finding R-F1b reproducer (Windows): fs.walk(root, max_depth) still fails with
HostIO when a REAL directory at depth == max_depth denies FILE_READ_ATTRIBUTES,
because the Windows directory listing (runtime-native/src/rtf_fs_ext.c,
fs_list_dir_entries, lines ~504-533) eagerly opens every real directory entry
with CreateFileW(FILE_READ_ATTRIBUTES | FILE_FLAG_BACKUP_SEMANTICS |
FILE_FLAG_OPEN_REPARSE_POINT) to read its file ID -- even for entries that
will never be descended (depth == max_depth).  On a stock Windows machine
C:\System Volume Information has a SYSTEM-only DACL, so walk("C:\", 1) fails
although the contract (5.9) requires the 31 top-level entries to be returned
(the directory is emitted but NOT descended; its identity is only needed
"下降某目录前").

Usage (repository root):  powershell -NoProfile -ExecutionPolicy Bypass -File repro_walk_identity_probe.ps1
#>
param([string]$Jadeer = '', [string]$Stage1 = '')
$ErrorActionPreference = 'Stop'
$repo = (Get-Location).Path
$here = $PSScriptRoot
if (-not $Jadeer) { $Jadeer = Join-Path $repo 'build\t6-runtime-foundations\release\Release\jadeer.exe' }
if (-not $Stage1) { $Stage1 = Join-Path $repo 'build\t6-runtime-foundations\attempt2\bootstrap\stage1.jbc' }
Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class T11OpenProbe {
  [DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)]
  public static extern SafeFileHandle CreateFileW(string name, uint access, uint share, IntPtr sa, uint disp, uint flags, IntPtr tmpl);
  public static string OpenReadAttributes(string path) {
    using (SafeFileHandle h = CreateFileW(path, 0x80u, 7u, IntPtr.Zero, 3u, 0x02000000u | 0x00200000u, IntPtr.Zero)) {
      return h.IsInvalid ? "FAIL err=" + Marshal.GetLastWin32Error() : "ok";
    }
  }
}
'@
$svi = 'C:\System Volume Information'
Write-Host ("[probe] enumeration attributes of '" + $svi + "' (FindFirstFile/GetFileAttributes path): " + ([IO.File]::GetAttributes($svi)).ToString())
Write-Host ("[probe] CreateFileW(FILE_READ_ATTRIBUTES|BACKUP_SEMANTICS|OPEN_REPARSE_POINT) on it (what fs_list_dir_entries does): " + [T11OpenProbe]::OpenReadAttributes($svi))
$probe = Join-Path $here 't11_walk_cdrive.jde'
$o = & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $repo 'tests\runtime_foundations\t7\repro\run_probe.ps1') -Probe $probe -Jadeer $Jadeer -Stage1 $Stage1 -Work "$env:TEMP\t7_review" 2>&1
$text = ($o | ForEach-Object { "$_" })
Write-Host '--- walk("C:\", 1) ---'
$text | ForEach-Object { Write-Host "    $_" }
if ($text -match 'Uncaught HostIO') { Write-Host 'WALK_IDENTITY_PROBE: FAIL (contract 5.9 expects the top-level entries, got HostIO)'; exit 1 }
Write-Host 'WALK_IDENTITY_PROBE: PASS'; exit 0
