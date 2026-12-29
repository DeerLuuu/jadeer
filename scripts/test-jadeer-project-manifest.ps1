param([string]$Jadeer = '')

$ErrorActionPreference = 'Continue'

$repo = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
if (-not $Jadeer) {
    $candidates = @(
        (Join-Path $repo 'build\Release\jadeer.exe'),
        (Join-Path $repo 'runtime-native\build\Release\jadeer.exe')
    )
    foreach ($c in $candidates) {
        if (Test-Path -LiteralPath $c -PathType Leaf) { $Jadeer = $c; break }
    }
}
if (-not $Jadeer -or -not (Test-Path -LiteralPath $Jadeer -PathType Leaf)) {
    Write-Host 'test-jadeer-project-manifest: jadeer.exe not found' -ForegroundColor Red
    exit 2
}
$Jadeer = (Resolve-Path -LiteralPath $Jadeer).Path
$script:checks = 0
$script:failed = 0

function Check {
    param([bool]$Condition, [string]$Label)
    $script:checks++
    if ($Condition) {
        Write-Host ('[PASS] ' + $Label)
    } else {
        $script:failed++
        Write-Host ('[FAIL] ' + $Label) -ForegroundColor Red
    }
}

function Run-Jadeer {
    param([string]$Cwd, [string[]]$Arguments)
    Push-Location -LiteralPath $Cwd
    try {
        $text = (& $Jadeer @Arguments 2>&1 | Out-String)
        $code = $LASTEXITCODE
    } finally {
        Pop-Location
    }
    return [pscustomobject]@{ Code = $code; Text = $text }
}

function Write-Text {
    param([string]$Path, [string]$Text)
    $parent = Split-Path -Parent $Path
    if (-not (Test-Path -LiteralPath $parent)) {
        New-Item -ItemType Directory -Force -Path $parent | Out-Null
    }
    [System.IO.File]::WriteAllText($Path, $Text, (New-Object System.Text.UTF8Encoding($false)))
}

$root = Join-Path $env:TEMP ('jadeer-manifest-test-' + [guid]::NewGuid().ToString('N').Substring(0, 12))
try {
    New-Item -ItemType Directory -Force -Path $root | Out-Null
    $proj = Join-Path $root 'proj'
    New-Item -ItemType Directory -Force -Path (Join-Path $proj 'app') | Out-Null
    Write-Text (Join-Path $proj 'app\main.jde') "func main() -> void:`n    print(`"Hello, Jadeer!`")`n"
    Write-Text (Join-Path $proj 'other.jde') "func main() -> void:`n    print(`"Other!`")`n"

    $full = @'
{
  "$schema": "https://example.invalid/jadeer.schema.json",
  "name": "manifest-demo",
  "description": "manifest test",
  "semaRoot": ".",
  "entry": "app/main.jde",
  "build": { "outDir": "out/deep", "artifactName": "demo.jbc" },
  "run": { "maxSteps": 100000 },
  "unknown": { "ignored": true }
}
'@
    $manifest = Join-Path $proj 'jadeer.json'
    Write-Text $manifest $full

    $r = Run-Jadeer $proj @('check')
    Check ($r.Code -eq 0 -and $r.Text.Contains('jadeer: check ok: app/main.jde')) 'check uses manifest entry and accepts metadata fields'

    $r = Run-Jadeer $proj @('run')
    Check ($r.Code -eq 0 -and $r.Text.Contains('Hello, Jadeer!')) 'run uses manifest entry and prints program output'

    $r = Run-Jadeer (Join-Path $proj 'app') @('run')
    Check ($r.Code -eq 0 -and $r.Text.Contains('Hello, Jadeer!')) 'run from a child directory finds manifest and resolves entry relative to project root'

    $r = Run-Jadeer $proj @('run', 'other.jde')
    Check ($r.Code -eq 0 -and $r.Text.Contains('Other!')) 'explicit entry argument overrides manifest entry'

    $r = Run-Jadeer $proj @('build')
    $built = Join-Path $proj 'out\deep\demo.jbc'
    Check ($r.Code -eq 0 -and (Test-Path -LiteralPath $built -PathType Leaf) -and ((Get-Item -LiteralPath $built).Length -gt 0)) 'build uses manifest build.outDir + build.artifactName and creates outDir'

    $r = Run-Jadeer $proj @('symbols', '--stdout')
    Check ($r.Code -eq 0 -and $r.Text.Contains('"format":"jadeer-symbols"') -and $r.Text.Contains('"schemaVersion":1')) 'symbols uses manifest entry when entry is omitted'

    Remove-Item -LiteralPath (Join-Path $proj 'out') -Recurse -Force
    $r = Run-Jadeer $proj @('build', '-o', 'override.jbc')
    Check ($r.Code -eq 0 -and (Test-Path -LiteralPath (Join-Path $proj 'override.jbc') -PathType Leaf) -and -not (Test-Path -LiteralPath (Join-Path $proj 'out'))) 'explicit -o overrides manifest build defaults and does not create outDir'

    Write-Text $manifest @'
{
  "semaRoot": ".",
  "entry": "app/main.jde",
  "build": { "outDir": "out2" }
}
'@
    $r = Run-Jadeer $proj @('build')
    Check ($r.Code -eq 0 -and (Test-Path -LiteralPath (Join-Path $proj 'out2\main.jbc') -PathType Leaf)) 'build.outDir alone uses entry basename as default artifact name'

    Write-Text $manifest @'
{
  "semaRoot": ".",
  "entry": "app/main.jde",
  "build": { "artifactName": "only.jbc" }
}
'@
    $r = Run-Jadeer $proj @('build')
    Check ($r.Code -eq 0 -and (Test-Path -LiteralPath (Join-Path $proj 'only.jbc') -PathType Leaf)) 'build.artifactName alone writes under manifest directory'

    Write-Text $manifest @'
{
  "semaRoot": ".",
  "entry": "app/main.jde",
  "run": { "maxSteps": 1 }
}
'@
    $r = Run-Jadeer $proj @('run')
    Check ($r.Code -eq 5 -and -not $r.Text.Contains('Hello, Jadeer!')) 'run.maxSteps limits the default VM step budget (exit 5)'
    $r = Run-Jadeer $proj @('run', '--max-steps', 'unlimited')
    Check ($r.Code -eq 0 -and $r.Text.Contains('Hello, Jadeer!')) 'explicit --max-steps overrides manifest run.maxSteps'

    Write-Text $manifest @'
{
  "semaRoot": ".",
  "entry": "app/main.jde",
  "run": { "maxSteps": "unlimited" }
}
'@
    $r = Run-Jadeer $proj @('run')
    Check ($r.Code -eq 0 -and $r.Text.Contains('Hello, Jadeer!')) 'run.maxSteps accepts the string unlimited'

    $invalid = @(
        @{ Json = '{"semaRoot":".","$schema":1}'; Needle = '$schema must be a non-empty string' },
        @{ Json = '{"semaRoot":".","$schema":""}'; Needle = '$schema must be a non-empty string' },
        @{ Json = '{"semaRoot":".","name":1}'; Needle = 'name must be a non-empty string' },
        @{ Json = '{"semaRoot":".","name":""}'; Needle = 'name must be a non-empty string' },
        @{ Json = '{"semaRoot":".","description":1}'; Needle = 'description must be a string' },
        @{ Json = '{"semaRoot":".","entry":""}'; Needle = 'entry must be a non-empty string' },
        @{ Json = '{"semaRoot":".","entry":1}'; Needle = 'entry must be a non-empty string' },
        @{ Json = '{"semaRoot":".","build":[]}'; Needle = 'build must be an object' },
        @{ Json = '{"semaRoot":".","build":{"outDir":""}}'; Needle = 'build.outDir must be a non-empty string' },
        @{ Json = '{"semaRoot":".","build":{"artifactName":"a/b.jbc"}}'; Needle = 'build.artifactName must be a non-empty file name without path separators' },
        @{ Json = '{"semaRoot":".","run":[]}'; Needle = 'run must be an object' },
        @{ Json = '{"semaRoot":".","run":{"maxSteps":-1}}'; Needle = "run.maxSteps must be 'unlimited' or a non-negative integer" },
        @{ Json = '{"semaRoot":".","run":{"maxSteps":1.5}}'; Needle = "run.maxSteps must be 'unlimited' or a non-negative integer" },
        @{ Json = '{"semaRoot":".","run":{"maxSteps":"10"}}'; Needle = "run.maxSteps must be 'unlimited' or a non-negative integer" }
    )
    foreach ($case in $invalid) {
        Write-Text $manifest $case.Json
        $r = Run-Jadeer $proj @('check')
        Check ($r.Code -eq 3 -and $r.Text.Contains($case.Needle)) ('invalid manifest rejected: ' + $case.Json)
    }

    Write-Text $manifest @'
{
  "semaRoot": ".",
  "entry": "app/main.jde",
  "unknownTopLevel": { "x": 1 }
}
'@
    $r = Run-Jadeer $proj @('check')
    Check ($r.Code -eq 0) 'unknown manifest fields are ignored'

    Write-Text $manifest @'
{
  "semaRoot": ".",
  "entry": "app/main.jde",
  "build": { "unknownBuild": true },
  "run": { "unknownRun": true }
}
'@
    $r = Run-Jadeer $proj @('check')
    Check ($r.Code -eq 0) 'unknown build/run subfields are ignored'

    Write-Text $manifest '{ "name": 1 }'
    $r = Run-Jadeer $proj @('check', 'app/main.jde', '--sema-root', '.')
    Check ($r.Code -eq 0) 'explicit --sema-root with explicit entry bypasses manifest discovery'

    $noentry = Join-Path $root 'noentry'
    New-Item -ItemType Directory -Force -Path $noentry | Out-Null
    Write-Text (Join-Path $noentry 'main.jde') "func main() -> void:`n    print(`"no entry`")`n"
    Write-Text (Join-Path $noentry 'jadeer.json') '{"semaRoot":"."}'
    $r = Run-Jadeer $noentry @('run')
    Check ($r.Code -eq 2 -and $r.Text.Contains("missing entry file (no 'entry' in jadeer.json)")) 'missing entry argument without manifest entry is a usage error'
} finally {
    if (Test-Path -LiteralPath $root) {
        Remove-Item -LiteralPath $root -Recurse -Force -ErrorAction SilentlyContinue
    }
}

if ($script:failed -eq 0) {
    Write-Host ('test-jadeer-project-manifest: ALL ' + $script:checks + ' ASSERTIONS PASS')
    exit 0
}
Write-Host ('test-jadeer-project-manifest: ' + $script:failed + ' of ' + $script:checks + ' assertions FAILED') -ForegroundColor Red
exit 1
