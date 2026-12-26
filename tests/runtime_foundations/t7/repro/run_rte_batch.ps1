<#
t7 review: runtime-error batch driver.  Each manifest line is
    <file.jde>|<expected first stderr line>|<expected exit code (default 1)>
Runs every case with run_probe semantics (fresh cwd under $Work), asserts
exit code + exact first stderr line, and prints PASS/FAIL per case plus a
summary.  Optionally checks exact stdout with a 4th field.
#>
param(
    [Parameter(Mandatory = $true)][string]$Manifest,
    [string]$Dir = '',
    [string]$Jadeer = '',
    [string]$Stage1 = '',
    [string]$Work = ''
)
$ErrorActionPreference = 'Stop'
$repo = (Get-Location).Path
if (-not $Jadeer) { $Jadeer = Join-Path $repo 'build\t6-runtime-foundations\attempt2\release\Release\jadeer.exe' }
if (-not $Stage1) { $Stage1 = Join-Path $repo 'build\t6-runtime-foundations\attempt2\bootstrap\stage1.jbc' }
if (-not $Dir) { $Dir = Split-Path -Parent $Manifest }
$Dir = (Resolve-Path -LiteralPath $Dir).Path
if (-not $Work) { $Work = Join-Path $env:TEMP ('t7_rte_' + [guid]::NewGuid().ToString('N').Substring(0, 8)) }
New-Item -ItemType Directory -Force -Path $Work | Out-Null
$Work = (Resolve-Path -LiteralPath $Work).Path
$env:JADEER_STAGE1 = (Resolve-Path -LiteralPath $Stage1).Path
$jadeerPath = (Resolve-Path -LiteralPath $Jadeer).Path
$utf8 = New-Object System.Text.UTF8Encoding($false)
$pass = 0; $fail = 0
foreach ($line in Get-Content -LiteralPath $Manifest) {
    if ($line.Trim() -eq '' -or $line.StartsWith('#')) { continue }
    $parts = $line.Split('|')
    $file = $parts[0]; $wantErr = $parts[1]
    $wantExit = 1; if ($parts.Count -ge 3 -and $parts[2] -ne '') { $wantExit = [int]$parts[2] }
    $wantOut = $null; if ($parts.Count -ge 4) { $wantOut = $parts[3] }
    $probe = Join-Path $Dir $file
    $outF = Join-Path $Work ($file + '.out.bin'); $errF = Join-Path $Work ($file + '.err.bin')
    Push-Location $Work
    try {
        $p = Start-Process -FilePath $jadeerPath -ArgumentList @('run', ('"' + $probe + '"')) -NoNewWindow -Wait -PassThru -RedirectStandardOutput $outF -RedirectStandardError $errF
        $code = $p.ExitCode
    } finally { Pop-Location }
    $outText = [string]::Join('', ($utf8.GetChars([IO.File]::ReadAllBytes($outF))))
    $errText = [string]::Join('', ($utf8.GetChars([IO.File]::ReadAllBytes($errF))))
    $first = ($errText -split "`r?`n")[0]
    $ok = ($code -eq $wantExit) -and ($first -ceq $wantErr)
    if ($null -ne $wantOut) { $o = ($outText -replace "`r`n", "`n").TrimEnd("`n"); $w = ($wantOut -replace "\\n", "`n").TrimEnd("`n"); $ok = $ok -and ($o -ceq $w) }
    if ($ok) { $pass++; Write-Host "[PASS] $file" }
    else {
        $fail++; Write-Host "[FAIL] $file  exit=$code first=[$first] want=[$wantErr]"
        if ($null -ne $wantOut) { Write-Host ("       stdout=[" + ($outText -replace "`r`n", "\n") + "] want=[" + ($wantOut -replace "`n", "\n") + "]") }
    }
}
Write-Host ''
Write-Host ("RTE BATCH: PASS $pass FAIL $fail")
if ($fail -eq 0) { exit 0 } else { exit 1 }
