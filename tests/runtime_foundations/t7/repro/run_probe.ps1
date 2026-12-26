<#
t7 review probe driver.  Runs one .jde probe with a given jadeer.exe +
candidate stage1 image, echoing exit code / stdout / stderr (bytes decoded
as UTF-8, CRLF kept as-is so byte-level checks stay possible).

Usage:
  powershell -NoProfile -ExecutionPolicy Bypass -File run_probe.ps1 `
      -Probe <file.jde> [-Jadeer <jadeer.exe>] [-Stage1 <candidate.jbc>] [-Work <dir>]
Any extra key=value pairs in -Env are exported for the child process.
#>
param(
    [Parameter(Mandatory = $true)][string]$Probe,
    [string]$Jadeer = '',
    [string]$Stage1 = '',
    [string]$Work = '',
    [string[]]$Env = @()
)
$ErrorActionPreference = 'Stop'
$repo = (Get-Location).Path
if (-not $Jadeer) { $Jadeer = Join-Path $repo 'build\t6-runtime-foundations\attempt2\release\Release\jadeer.exe' }
if (-not $Stage1) { $Stage1 = Join-Path $repo 'build\t6-runtime-foundations\attempt2\bootstrap\stage1.jbc' }
if (-not $Work) {
    $Work = Join-Path $env:TEMP ('t7_probe_' + [guid]::NewGuid().ToString('N').Substring(0, 8))
}
New-Item -ItemType Directory -Force -Path $Work | Out-Null
$Work = (Resolve-Path -LiteralPath $Work).Path
$env:JADEER_STAGE1 = (Resolve-Path -LiteralPath $Stage1).Path
foreach ($kv in $Env) {
    $i = $kv.IndexOf('=')
    if ($i -gt 0) { [Environment]::SetEnvironmentVariable($kv.Substring(0, $i), $kv.Substring($i + 1), 'Process') }
}
$jadeerPath = (Resolve-Path -LiteralPath $Jadeer).Path
$probePath = (Resolve-Path -LiteralPath $Probe).Path
$outF = Join-Path $Work 'stdout.bin'
$errF = Join-Path $Work 'stderr.bin'
Push-Location $Work
try {
    $p = Start-Process -FilePath $jadeerPath -ArgumentList @('run', ('"' + $probePath + '"')) -NoNewWindow -Wait -PassThru -RedirectStandardOutput $outF -RedirectStandardError $errF
    $code = $p.ExitCode
} finally { Pop-Location }
$utf8 = New-Object System.Text.UTF8Encoding($false)
$outText = [string]::Join('', ($utf8.GetChars([IO.File]::ReadAllBytes($outF))))
$errText = [string]::Join('', ($utf8.GetChars([IO.File]::ReadAllBytes($errF))))
Write-Output ("EXIT " + $code)
Write-Output '--- STDOUT ---'
Write-Output $outText
Write-Output '--- STDERR ---'
Write-Output $errText
exit $code
