# t5 independent async verification: build + run the C runtime harness against
# build/Release/jadeer_rt.lib, then run the Python program-level runner.
#
# Usage (repo root):
#   powershell -ExecutionPolicy Bypass -File scripts/t5-async-independent-verify.ps1
#
# Requires an installed Visual Studio (vcvars64.bat found through vswhere) and
# Python 3 on PATH.  The C harness object/exe and the Python runner work dir go
# to build/t5-verify/ and are NOT part of the repository deliverables.
param(
    [string]$Jadeer = "",
    [string]$Vm = "",
    [string]$Jbc = "",
    [string]$WorkDir = ""
)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
if (-not $Jadeer) { $Jadeer = Join-Path $root "build\Release\jadeer.exe" }
if (-not $Vm)     { $Vm     = Join-Path $root "build\Release\jadeer-vm.exe" }
if (-not $Jbc)    { $Jbc    = Join-Path $root "build\Release\jadeer-jbc.exe" }
if (-not $WorkDir){ $WorkDir = Join-Path $root "build\t5-verify" }
New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
$cfile = Join-Path $root "runtime-native\tests\async-independent\t5_async_runtime_independent.c"
$exe   = Join-Path $WorkDir "t5_async_runtime_independent.exe"
$obj   = Join-Path $WorkDir "t5_async_runtime_independent.obj"
$log   = Join-Path $WorkDir "t5-independent.log"

$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { throw "vswhere.exe not found; install Visual Studio 2022 or run the cl command documented in the C harness header" }
$vs = & $vswhere -latest -products * -property installationPath | Select-Object -First 1
if (-not $vs) { throw "no Visual Studio installation found via vswhere" }
$vcvars = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"
if (-not (Test-Path $vcvars)) { throw "vcvars64.bat not found at $vcvars" }

Write-Host "== compile C runtime harness =="
$cmd = '"' + $vcvars + '" >nul && cl /nologo /W4 /wd4127 /std:c11 /utf-8 /MD ' +
       '/I "' + (Join-Path $root "runtime-native\include") + '" ' +
       '/I "' + (Join-Path $root "runtime-native\src") + '" ' +
       '"' + $cfile + '" /Fe:"' + $exe + '" /Fo:"' + $obj + '" ' +
       '/link "' + (Join-Path $root "build\Release\jadeer_rt.lib") + '"'
cmd /c $cmd 2>&1 | Tee-Object -FilePath (Join-Path $WorkDir "t5-c-harness-build.log") | Select-Object -Last 5
if ($LASTEXITCODE -ne 0) { throw "C harness compile failed (exit $LASTEXITCODE)" }

Write-Host "== run C runtime harness =="
& $exe 2>&1 | Tee-Object -FilePath $log
if ($LASTEXITCODE -ne 0) { throw "C runtime harness failed (exit $LASTEXITCODE)" }

Write-Host "== run Python program-level runner =="
Push-Location $root
try {
    python (Join-Path $root "scripts\t5-async-independent-verify.py") `
        --jadeer $Jadeer --vm $Vm --jbc $Jbc --work (Join-Path $WorkDir "pyrun") `
        2>&1 | Tee-Object -FilePath $log -Append
    $rc = $LASTEXITCODE
} finally {
    Pop-Location
}
if ($rc -ne 0) { throw "Python async verification failed (exit $rc)" }
Write-Host "T5 INDEPENDENT VERIFY (C harness + Python runner): PASS"
exit 0
