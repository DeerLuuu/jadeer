<#
.SYNOPSIS
End-to-end checks for the generic Jadeer CLI command extension mechanism
(jadeer-cli-extension.json v1): discovery, help, dispatch, stdio and exit codes.

.DESCRIPTION
Uses only the fake test extension "foo" built by the CMake target
test_jadeer_cli_extension_foo (output name test_jadeer_cli_extension_foo.exe).
No product-specific manifest or executable is referenced here.

Every invocation gets an explicitly controlled environment: the known
JADEER_EXTENSION_PATH / FOO_* / JADEER_CLI_EXTENSION_* variables are removed
from the inherited block and the test's own values are applied.  All scratch
directories live under the system temporary directory and are removed at the
end unless -Keep is passed.

Exit codes: 0 = all checks passed, 1 = at least one check failed,
            2 = environment/usage error (missing executable, bad parameters).

.PARAMETER Jadeer
Path to jadeer.exe.  Defaults to <repo>\build\Release\jadeer.exe.

.PARAMETER FooExe
Path to the fake extension executable.  Defaults to
<repo>\build\Release\test_jadeer_cli_extension_foo.exe (or the one next to
jadeer.exe).

.PARAMETER Keep
Keep the temporary scratch directory (its path is printed).

.EXAMPLE
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\test-jadeer-cli-extension.ps1
#>
param(
    [string]$Jadeer = '',
    [string]$FooExe = '',
    [switch]$Keep
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0

$script:Repo = Split-Path -Parent $PSScriptRoot

if (-not $Jadeer) {
    $cands = @(
        (Join-Path $script:Repo 'build\Release\jadeer.exe'),
        (Join-Path $script:Repo 'runtime-native\out\build\x64-Debug\jadeer.exe'),
        (Join-Path $script:Repo 'runtime-native\build\Release\jadeer.exe')
    )
    foreach ($c in $cands) {
        if (Test-Path -LiteralPath $c -PathType Leaf) { $Jadeer = $c; break }
    }
}
if (-not $Jadeer -or -not (Test-Path -LiteralPath $Jadeer -PathType Leaf)) {
    Write-Host 'test-jadeer-cli-extension: jadeer.exe not found (build the jadeer target or pass -Jadeer)' -ForegroundColor Red
    exit 2
}
$script:JadeerPath = (Resolve-Path -LiteralPath $Jadeer).Path

if (-not $FooExe) {
    $fooCands = @(
        (Join-Path (Split-Path -Parent $script:JadeerPath) 'test_jadeer_cli_extension_foo.exe'),
        (Join-Path $script:Repo 'build\Release\test_jadeer_cli_extension_foo.exe')
    )
    foreach ($c in $fooCands) {
        if (Test-Path -LiteralPath $c -PathType Leaf) { $FooExe = $c; break }
    }
}
if (-not $FooExe -or -not (Test-Path -LiteralPath $FooExe -PathType Leaf)) {
    Write-Host 'test-jadeer-cli-extension: fake extension executable not found (build the test_jadeer_cli_extension_foo target or pass -FooExe)' -ForegroundColor Red
    exit 2
}
$script:FooPath = (Resolve-Path -LiteralPath $FooExe).Path

$script:Utf8NoBom = New-Object System.Text.UTF8Encoding($false)
$script:Latin1 = [System.Text.Encoding]::GetEncoding(28591)
$script:Checks = 0
$script:Failures = 0

# Baseline top-level help of the CLI without any discoverable extension command
# (0.5.0 / B1-13: the help now advertises `run --max-steps`; build --help is
# unchanged from the pre-change output).
# JSON symbol export (docs/JSON_SYMBOL_EXPORT_CONTRACT.md section 8): the top-level
# help gained the `jadeer symbols ...` usage line and its `symbols` command line;
# all pre-existing lines are unchanged.  The clean-help length/SHA baseline was
# refreshed to the new output, not relaxed.
$script:BaselineHelpSha = 'ed8c97cec10dc25581b690e02ce2216510a571dc52726c74229f584a2c797f6d'
$script:BaselineHelpLen = 2598
$script:BaselineBuildHelpSha = 'ab3269e5fb2ba29fc9d8db925d9c1adc71f6682c6b7992efffb2cc03337d77c6'
$script:BaselineBuildHelpLen = 1377

function Get-Sha256Hex {
    param([byte[]]$Bytes)
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        return ([System.BitConverter]::ToString($sha.ComputeHash($Bytes)) -replace '-', '').ToLowerInvariant()
    } finally {
        $sha.Dispose()
    }
}

function ConvertTo-Bytes {
    param([string]$Text)
    return $script:Utf8NoBom.GetBytes($Text)
}

function Test-BytesEqual {
    param([byte[]]$A, [byte[]]$B)
    if ($null -eq $A -or $null -eq $B) { return $false }
    if ($A.Length -ne $B.Length) { return $false }
    for ($i = 0; $i -lt $A.Length; $i++) {
        if ($A[$i] -ne $B[$i]) { return $false }
    }
    return $true
}

function Test-AsciiEqual {
    param([byte[]]$Bytes, [string]$Text)
    return (Test-BytesEqual $Bytes (ConvertTo-Bytes $Text))
}

function Get-AsciiText {
    param([byte[]]$Bytes)
    return [System.Text.Encoding]::UTF8.GetString($Bytes)
}

function Check {
    param([bool]$Condition, [string]$Label)
    $script:Checks++
    if ($Condition) {
        Write-Host ('[PASS] ' + $Label)
    } else {
        $script:Failures++
        Write-Host ('[FAIL] ' + $Label) -ForegroundColor Red
    }
}

function Quote-Arg {
    param([string]$Value)
    if ($Value.Length -gt 0 -and $Value -notmatch '[\s"]') { return $Value }
    $sb = New-Object System.Text.StringBuilder
    [void]$sb.Append('"')
    $backslashes = 0
    for ($i = 0; $i -lt $Value.Length; $i++) {
        $ch = $Value[$i]
        if ($ch -eq '\') { $backslashes++; continue }
        if ($ch -eq '"') {
            [void]$sb.Append([char]'\', $backslashes * 2 + 1)
            [void]$sb.Append('"')
            $backslashes = 0
            continue
        }
        if ($backslashes -gt 0) { [void]$sb.Append([char]'\', $backslashes); $backslashes = 0 }
        [void]$sb.Append($ch)
    }
    if ($backslashes -gt 0) { [void]$sb.Append([char]'\', $backslashes * 2) }
    [void]$sb.Append('"')
    return $sb.ToString()
}

function Invoke-Exe {
    param(
        [string]$Exe,
        [string[]]$Arguments = @(),
        [string]$Cwd = '',
        [hashtable]$Env = @{},
        [byte[]]$Stdin = @()
    )
    # stdio is redirected through files so that byte transparency (binary
    # stdin/stdout/stderr) can be checked without text-encoder interventions.
    $inFile = Join-Path $script:IoDir 'stdin.bin'
    $outFile = Join-Path $script:IoDir 'stdout.bin'
    $errFile = Join-Path $script:IoDir 'stderr.bin'
    [System.IO.File]::WriteAllBytes($inFile, $Stdin)

    $known = @('JADEER_EXTENSION_PATH', 'FOO_MARKER', 'FOO_ENV', 'FOO_EXIT_CODE', 'FOO_STDERR',
               'JADEER_CLI_EXTENSION_ROOT', 'JADEER_CLI_EXTENSION_MANIFEST', 'JADEER_CLI_EXTENSION_COMMAND')
    $saved = @{}
    foreach ($k in $known) { $saved[$k] = [Environment]::GetEnvironmentVariable($k, 'Process') }
    # Explicitly neutralise host state for the variables this test controls.
    foreach ($k in $known) { [Environment]::SetEnvironmentVariable($k, $null, 'Process') }
    foreach ($k in @($Env.Keys)) {
        if ($null -eq $Env[$k]) {
            [Environment]::SetEnvironmentVariable([string]$k, $null, 'Process')
        } else {
            [Environment]::SetEnvironmentVariable([string]$k, [string]$Env[$k], 'Process')
        }
    }

    $exitCode = -1
    $p = $null
    try {
        $sp = @{
            FilePath               = $Exe
            WorkingDirectory       = $Cwd
            RedirectStandardInput  = $inFile
            RedirectStandardOutput = $outFile
            RedirectStandardError  = $errFile
            PassThru               = $true
            NoNewWindow            = $true
        }
        $argLine = (($Arguments | ForEach-Object { Quote-Arg ([string]$_) }) -join ' ')
        if ($argLine.Length -gt 0) { $sp['ArgumentList'] = $argLine }
        $p = Start-Process @sp
        # Windows PowerShell 5.1 loses ExitCode after Start-Process unless the
        # process handle has been cached while the process is still running.
        $null = $p.Handle
        if (-not $p.WaitForExit(120000)) {
            try { $p.Kill() } catch { }
            throw "process timed out: $Exe $($Arguments -join ' ')"
        }
        $exitCode = $p.ExitCode
    } finally {
        if ($null -ne $p) { $p.Dispose() }
        foreach ($k in $known) {
            [Environment]::SetEnvironmentVariable($k, $saved[$k], 'Process')
        }
    }
    $outBytes = [System.IO.File]::ReadAllBytes($outFile)
    $errBytes = [System.IO.File]::ReadAllBytes($errFile)
    return [pscustomobject]@{
        ExitCode = $exitCode
        Out = $outBytes
        Err = $errBytes
        OutText = $script:Utf8NoBom.GetString($outBytes)
        ErrText = $script:Utf8NoBom.GetString($errBytes)
    }
}

function Invoke-Jadeer {
    param(
        [string[]]$Arguments = @(),
        [string]$Cwd = '',
        [hashtable]$Env = @{},
        [byte[]]$Stdin = @()
    )
    return (Invoke-Exe -Exe $script:JadeerPath -Arguments $Arguments -Cwd $Cwd -Env $Env -Stdin $Stdin)
}

function Write-TextFile {
    param([string]$Path, [string]$Text)
    $dir = Split-Path -Parent $Path
    if ($dir -and -not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
    [System.IO.File]::WriteAllText($Path, $Text, $script:Utf8NoBom)
}

function ConvertFrom-HexToUtf8 {
    param([string]$Hex)
    if ($Hex -eq '-') { return $null }
    $n = [int]($Hex.Length / 2)
    $b = New-Object byte[] $n
    for ($i = 0; $i -lt $n; $i++) {
        $b[$i] = [Convert]::ToByte($Hex.Substring($i * 2, 2), 16)
    }
    return $script:Utf8NoBom.GetString($b)
}

# Parse the fake extension's stdout report (see runtime-native/tests/cli_extension_foo.c).
function Get-FooMeta {
    param([byte[]]$Out)
    $latin = $script:Latin1.GetString($Out)
    $marker = "--stdin--`n"
    $mi = $latin.IndexOf($marker)
    if ($mi -lt 0) { return $null }
    $head = $latin.Substring(0, $mi)
    $meta = @{
        Argc = -1
        Argv = New-Object System.Collections.ArrayList
        Cwd = $null
        FooEnv = $null
        ExtRoot = $null
        ExtManifest = $null
        ExtCommand = $null
        StdinDeclared = -1
        StdinBytes = (New-Object byte[] 0)
    }
    foreach ($line in ($head -split "`n")) {
        if ($line -match '^argc=(\d+)$') {
            $meta.Argc = [int]$Matches[1]
        } elseif ($line -match '^arg=(\d+):(.*)$') {
            [void]$meta.Argv.Add((ConvertFrom-HexToUtf8 $Matches[2]))
        } elseif ($line -match '^cwd=(.*)$') {
            $meta.Cwd = ConvertFrom-HexToUtf8 $Matches[1]
        } elseif ($line -match '^FOO_ENV=(.*)$') {
            $meta.FooEnv = ConvertFrom-HexToUtf8 $Matches[1]
        } elseif ($line -match '^JADEER_CLI_EXTENSION_ROOT=(.*)$') {
            $meta.ExtRoot = ConvertFrom-HexToUtf8 $Matches[1]
        } elseif ($line -match '^JADEER_CLI_EXTENSION_MANIFEST=(.*)$') {
            $meta.ExtManifest = ConvertFrom-HexToUtf8 $Matches[1]
        } elseif ($line -match '^JADEER_CLI_EXTENSION_COMMAND=(.*)$') {
            $meta.ExtCommand = ConvertFrom-HexToUtf8 $Matches[1]
        } elseif ($line -match '^stdin-bytes=(\d+)$') {
            $meta.StdinDeclared = [int]$Matches[1]
        }
    }
    $start = $mi + $marker.Length
    if ($start -lt $Out.Length) {
        $rest = New-Object byte[] ($Out.Length - $start)
        [Array]::Copy($Out, $start, $rest, 0, $rest.Length)
        $meta.StdinBytes = $rest
    }
    return $meta
}

function New-ManifestOne {
    param(
        [string]$ExtName = 'foo-ext',
        [string]$Version = '1.2.3',
        [string]$Cmd = 'foo',
        [string]$Summary = 'Fake foo extension',
        [string]$Usage = 'jadeer foo [args...]',
        [string]$Executable = 'bin/foo.exe'
    )
    $obj = [ordered]@{
        manifest_version = 1
        name             = $ExtName
        version          = $Version
        description      = 'fake extension used by generic CLI tests'
        commands         = @(
            [ordered]@{
                name       = $Cmd
                summary    = $Summary
                usage      = $Usage
                executable = $Executable
            }
        )
    }
    return ($obj | ConvertTo-Json -Depth 8)
}

function New-ManifestCommands {
    param([string]$ExtName, [string]$Version, [string[]]$Commands)
    $entries = @()
    foreach ($c in $Commands) {
        $entries += [ordered]@{
            name       = $c
            summary    = "$c fake summary"
            usage      = "jadeer $c [args...]"
            executable = 'bin/foo.exe'
        }
    }
    $obj = [ordered]@{
        manifest_version = 1
        name             = $ExtName
        version          = $Version
        description      = 'fake extension used by generic CLI tests'
        commands         = $entries
    }
    return ($obj | ConvertTo-Json -Depth 8)
}

# Create <Root>\<Dir>\bin\foo.exe and its jadeer-cli-extension.json.
function New-Extension {
    param([string]$Root, [string]$Dir, [string]$ManifestText, [switch]$WithExe)
    $ext = Join-Path $Root $Dir
    $bin = Join-Path $ext 'bin'
    New-Item -ItemType Directory -Force -Path $bin | Out-Null
    if ($WithExe) {
        Copy-Item -LiteralPath $script:FooPath -Destination (Join-Path $bin 'foo.exe') -Force
    }
    [System.IO.File]::WriteAllText((Join-Path $ext 'jadeer-cli-extension.json'), $ManifestText, $script:Utf8NoBom)
    return $ext
}

function New-Dir {
    param([string]$Path)
    New-Item -ItemType Directory -Force -Path $Path | Out-Null
    return $Path
}

# ---- scratch area ----------------------------------------------------------

$script:Root = Join-Path $env:TEMP ('jadeer-cli-ext-ps-' + [guid]::NewGuid().ToString('N').Substring(0, 12))
New-Item -ItemType Directory -Force -Path $script:Root | Out-Null
$script:Root = (Resolve-Path -LiteralPath $script:Root).Path.TrimEnd('\')
$script:IoDir = Join-Path $script:Root '_io'
New-Item -ItemType Directory -Force -Path $script:IoDir | Out-Null

try {
    $clean = New-Dir (Join-Path $script:Root 'clean')
    $r = Invoke-Jadeer -Arguments @('--help') -Cwd $clean

    # =====================================================================
    # G-01 / G-19: top-level help on a clean cwd is byte-identical
    # =====================================================================
    Check ($r.ExitCode -eq 0) 'G-01 clean --help exit 0'
    Check ($r.Err.Length -eq 0) 'G-01 clean --help stderr empty'
    Check ($r.Out.Length -eq $script:BaselineHelpLen) 'G-01 clean --help length equals baseline'
    Check ((Get-Sha256Hex $r.Out) -eq $script:BaselineHelpSha) 'G-01 clean --help SHA-256 equals baseline'
    Check (-not (Get-AsciiText $r.Out).Contains('Extension commands:')) 'G-01 clean --help has no extension section'

    $cleanHelp = $r.Out
    $r = Invoke-Jadeer -Arguments @('-h') -Cwd $clean
    Check ($r.ExitCode -eq 0 -and (Test-BytesEqual $r.Out $cleanHelp) -and $r.Err.Length -eq 0) 'G-01 -h equals --help byte-for-byte'

    $r = Invoke-Jadeer -Arguments @('--help', 'extra', '--bogus') -Cwd $clean
    Check ($r.ExitCode -eq 0 -and (Test-BytesEqual $r.Out $cleanHelp) -and $r.Err.Length -eq 0) 'G-19 --help ignores trailing tokens'

    $r = Invoke-Jadeer -Arguments @('--version', 'extra', 'tokens') -Cwd $clean
    Check ($r.ExitCode -eq 0 -and (Test-AsciiEqual $r.Out "jadeer 1.0.0`nVM 0.3.0`n") -and $r.Err.Length -eq 0) 'G-19 --version ignores trailing tokens (two lines)'

    # =====================================================================
    # G-17: unknown subcommand / missing subcommand usage errors
    # =====================================================================
    $unknownUsage = "jadeer: usage error: unknown subcommand (expected build, run, check, new or init)`nTry 'jadeer --help' for more information.`n"
    $missingUsage = "jadeer: usage error: missing subcommand (expected build, run, check, new or init)`nTry 'jadeer --help' for more information.`n"
    foreach ($a in @('frobnicate', '--bogus')) {
        $r = Invoke-Jadeer -Arguments @($a) -Cwd $clean
        Check ($r.ExitCode -eq 2 -and $r.Out.Length -eq 0 -and (Test-AsciiEqual $r.Err $unknownUsage)) "G-17 $a => exit 2 + exact two-line usage error"
    }
    $r = Invoke-Jadeer -Arguments @() -Cwd $clean
    Check ($r.ExitCode -eq 2 -and $r.Out.Length -eq 0 -and (Test-AsciiEqual $r.Err $missingUsage)) 'G-17 no args => missing subcommand usage error'

    # =====================================================================
    # G-18: built-ins and --version never read CLI manifests
    # =====================================================================
    $g18 = New-Dir (Join-Path $script:Root 'g18')
    $g18ext = New-Dir (Join-Path $g18 'extensions')
    [void](New-Extension -Root $g18ext -Dir 'broken' -ManifestText '{"manifest_version":1' -WithExe:$false)
    Write-TextFile (Join-Path $g18 'hello.jde') "func main() -> void:`n    print(`"hi`")`n"

    $r = Invoke-Jadeer -Arguments @('--version') -Cwd $g18
    Check ($r.ExitCode -eq 0 -and $r.Err.Length -eq 0 -and (Test-AsciiEqual $r.Out "jadeer 1.0.0`nVM 0.3.0`n")) 'G-18 --version unaffected by a broken manifest'

    $r = Invoke-Jadeer -Arguments @('build', '--help') -Cwd $g18
    Check ($r.ExitCode -eq 0 -and $r.Err.Length -eq 0 -and $r.Out.Length -eq $script:BaselineBuildHelpLen -and (Get-Sha256Hex $r.Out) -eq $script:BaselineBuildHelpSha) 'G-18 build --help byte-identical, no discovery warning'

    $r = Invoke-Jadeer -Arguments @('check', 'hello.jde') -Cwd $g18
    Check ($r.ExitCode -eq 0 -and (Test-AsciiEqual $r.Out "jadeer: check ok: hello.jde`n") -and $r.Err.Length -eq 0) 'G-18 check hello.jde succeeds with broken CLI manifest present, stderr empty'

    $r = Invoke-Jadeer -Arguments @('--help') -Cwd $g18
    Check ($r.ExitCode -eq 0 -and (Test-BytesEqual $r.Out $cleanHelp) -and $r.ErrText.Contains("jadeer: warning: ignoring CLI extension manifest '")) 'G-18 --help warns on stderr, stdout unchanged'

    # =====================================================================
    # G-02: help section exact format with subcommands
    # =====================================================================
    $g02 = New-Dir (Join-Path $script:Root 'g02')
    $g02extroot = New-Dir (Join-Path $g02 'extensions')
    $g02json = @'
{
  "manifest_version": 1,
  "name": "foo-ext",
  "version": "1.2.3",
  "description": "Fake generic test extension.",
  "commands": [
    {
      "name": "foo",
      "summary": "Fake foo extension",
      "usage": "jadeer foo [args...]",
      "executable": "bin/foo.exe",
      "subcommands": [
        {"name": "alpha", "summary": "First fake subcommand"},
        {"name": "beta", "summary": "Second fake subcommand", "usage": "jadeer foo beta"}
      ]
    }
  ]
}
'@
    $g02ext = New-Extension -Root $g02extroot -Dir 'foo' -ManifestText $g02json -WithExe
    $g02mp = Join-Path $g02ext 'jadeer-cli-extension.json'
    $block = "`nExtension commands:`n  foo - Fake foo extension`n      usage: jadeer foo [args...]`n      source: $g02mp (foo-ext 1.2.3)`n      subcommands:`n        alpha - First fake subcommand`n        beta - Second fake subcommand`n"
    $expected = [byte[]]($cleanHelp + (ConvertTo-Bytes $block))
    $r = Invoke-Jadeer -Arguments @('--help') -Cwd $g02
    Check ($r.ExitCode -eq 0 -and $r.Err.Length -eq 0 -and (Test-BytesEqual $r.Out $expected)) 'G-02 help = baseline + exact Extension commands section'
    $r = Invoke-Jadeer -Arguments @('-h') -Cwd $g02
    Check ((Test-BytesEqual $r.Out $expected)) 'G-02 -h shows the same extension section'

    # =====================================================================
    # G-07 / G-21: argv forwarding and Unicode/space path round trips
    # =====================================================================
    $g21 = New-Dir (Join-Path $script:Root 'g21 工作 目录 & x')
    $g21extroot = New-Dir (Join-Path $g21 'extensions')
    $g21json = New-ManifestOne -Summary 'Unicode foo' -Usage 'jadeer foo [args...]'
    $g21ext = New-Extension -Root $g21extroot -Dir '扩展 foo' -ManifestText $g21json -WithExe
    $g21mp = Join-Path $g21ext 'jadeer-cli-extension.json'
    $g21exe = Join-Path (Join-Path $g21ext 'bin') 'foo.exe'
    $argv = @('foo', 'a', 'b c', '', '--help', '-h', '--', '--name', 'x', '中文🙂', 'q"r', 'tail\', 'with space\')
    $r = Invoke-Jadeer -Arguments $argv -Cwd $g21
    Check ($r.ExitCode -eq 0 -and $r.Err.Length -eq 0) 'G-07/G-21 dispatch exit 0, core stderr empty'
    $meta = Get-FooMeta $r.Out
    Check ($null -ne $meta) 'G-07 foo report parses'
    if ($null -ne $meta) {
        Check ($meta.Argc -eq $argv.Length) 'G-07 child argc equals forwarded argument count'
        $argvOk = ($meta.Argv.Count -eq $argv.Length)
        if ($argvOk) {
            if ($meta.Argv[0] -ne $g21exe) { $argvOk = $false }
            for ($i = 1; $i -lt $argv.Length; $i++) {
                if ([string]$meta.Argv[$i] -ne $argv[$i]) { $argvOk = $false }
            }
        }
        Check $argvOk 'G-07/G-21 argv byte-exact (empty, quotes, trailing backslash, Unicode), argv[0] = resolved exe'
        Check ($meta.Cwd -eq $g21) 'G-10 cwd equals caller cwd'
        Check ($meta.ExtRoot -eq $g21ext) 'G-10 JADEER_CLI_EXTENSION_ROOT is the manifest directory'
        Check ($meta.ExtManifest -eq $g21mp) 'G-10 JADEER_CLI_EXTENSION_MANIFEST is the manifest path'
        Check ($meta.ExtCommand -eq 'foo') 'G-10 JADEER_CLI_EXTENSION_COMMAND is the command name'
    }
    $r = Invoke-Jadeer -Arguments @('foo', '参数 空格', 'emoji🙂', '引号"q"', 'tail\') -Cwd $g21
    $meta2 = Get-FooMeta $r.Out
    Check ($r.ExitCode -eq 0 -and $null -ne $meta2 -and $meta2.Argc -eq 5 -and $meta2.Argv[1] -eq '参数 空格' -and $meta2.Argv[2] -eq 'emoji🙂' -and $meta2.Argv[3] -eq '引号"q"' -and $meta2.Argv[4] -eq 'tail\') 'G-21 Unicode arguments forwarded byte-exact'

    # =====================================================================
    # G-08: exit codes pass through unchanged
    # =====================================================================
    foreach ($code in @(0, 1, 2, 3, 7, 42, 125)) {
        $r = Invoke-Jadeer -Arguments @('foo', '--exit', [string]$code) -Cwd $g02
        $m = Get-FooMeta $r.Out
        Check ($r.ExitCode -eq $code -and $null -ne $m -and $m.Argc -eq 3 -and $r.Err.Length -eq 0) "G-08 foo --exit $code => exit $code (not remapped)"
    }

    # =====================================================================
    # G-09: stdin echo / stderr transparency (binary, long input)
    # =====================================================================
    $text = [System.Text.Encoding]::UTF8.GetBytes("héllo 中文 🙂`nline2`n")
    $longIns = New-Object byte[] 131072
    for ($i = 0; $i -lt $longIns.Length; $i++) { $longIns[$i] = [byte](($i * 37 + 11) % 256) }
    $longIns[0] = 0
    $longIns[($longIns.Length - 1)] = 255
    $stdinCases = @(
        @{ Label = 'empty'; Bytes = (New-Object byte[] 0) },
        @{ Label = 'utf8'; Bytes = $text },
        @{ Label = 'long binary'; Bytes = $longIns }
    )
    foreach ($sc in $stdinCases) {
        $r = Invoke-Jadeer -Arguments @('foo') -Cwd $g02 -Env @{ FOO_STDERR = '1' } -Stdin $sc.Bytes
        $m = Get-FooMeta $r.Out
        $echoOk = $false
        if ($null -ne $m) {
            $echoOk = ($m.StdinDeclared -eq $sc.Bytes.Length) -and (Test-BytesEqual $m.StdinBytes $sc.Bytes)
        }
        Check ($r.ExitCode -eq 0 -and $echoOk -and (Test-AsciiEqual $r.Err "foo: stderr marker`n")) "G-09 $($sc.Label): stdin echoed byte-exact, stderr transparent"
    }
    $r = Invoke-Jadeer -Arguments @('foo') -Cwd $g02
    Check ($r.Err.Length -eq 0) 'G-09 silent fake extension keeps stderr empty (core adds nothing)'

    # =====================================================================
    # G-10: inherited env is preserved, three context vars are overridden
    # =====================================================================
    $g10 = New-Dir (Join-Path $script:Root 'g10')
    $g10cwd = New-Dir (Join-Path (Join-Path $g10 'sub') 'dir')
    $g10root = New-Dir (Join-Path $g10 'envroot')
    $g10json = New-ManifestCommands -ExtName 'env-ext' -Version '1.0.0' -Commands @('foo')
    $g10ext = New-Extension -Root $g10root -Dir 'foo' -ManifestText $g10json -WithExe
    $g10mp = Join-Path $g10ext 'jadeer-cli-extension.json'
    $r = Invoke-Jadeer -Arguments @('foo') -Cwd $g10cwd -Env @{
        JADEER_EXTENSION_PATH        = $g10root
        JADEER_CLI_EXTENSION_ROOT    = 'WRONG'
        FOO_ENV                      = 'bar'
    }
    $m = Get-FooMeta $r.Out
    Check ($r.ExitCode -eq 0 -and $null -ne $m) 'G-10 env-root dispatch exit 0'
    if ($null -ne $m) {
        Check ($m.Cwd -eq $g10cwd) 'G-10 subdirectory cwd is inherited'
        Check ($m.FooEnv -eq 'bar') 'G-10 unrelated inherited variable FOO_ENV survives'
        Check ($m.ExtRoot -eq $g10ext -and $m.ExtRoot -ne 'WRONG') 'G-10 ROOT is overridden with manifest directory'
        Check ($m.ExtManifest -eq $g10mp) 'G-10 MANIFEST points at the absolute manifest path'
        Check ($m.ExtCommand -eq 'foo') 'G-10 COMMAND is the invoked command name'
    }

    # =====================================================================
    # G-13 / G-20: missing executable and non-executable file => exit 3
    # =====================================================================
    $g13 = New-Dir (Join-Path $script:Root 'g13')
    $g13er = New-Dir (Join-Path $g13 'extensions')
    $g13json = New-ManifestOne -Summary 'Missing foo' -Executable 'bin/missing.exe'
    $g13ext = New-Extension -Root $g13er -Dir 'foo' -ManifestText $g13json -WithExe
    $g13mp = Join-Path $g13ext 'jadeer-cli-extension.json'
    $g13exe = Join-Path (Join-Path $g13ext 'bin') 'missing.exe'
    $r = Invoke-Jadeer -Arguments @('--help') -Cwd $g13
    Check ($r.ExitCode -eq 0 -and $r.Err.Length -eq 0 -and (Get-AsciiText $r.Out).Contains("`n  foo - Missing foo`n")) 'G-13 missing exe is still listed by --help (no stat at discovery)'
    $r = Invoke-Jadeer -Arguments @('foo', 'x') -Cwd $g13
    Check ($r.ExitCode -eq 3 -and $r.Out.Length -eq 0) 'G-13 missing executable => exit 3, stdout empty'
    Check (Test-AsciiEqual $r.Err "jadeer: error: cannot run CLI extension command 'foo': executable not found: $g13exe (manifest $g13mp)`n") 'G-13 exact missing-executable error names command, exe and manifest'

    $g20 = New-Dir (Join-Path $script:Root 'g20')
    $g20er = New-Dir (Join-Path $g20 'extensions')
    $g20json = New-ManifestOne -Summary 'Bad PE foo'
    $g20ext = New-Extension -Root $g20er -Dir 'foo' -ManifestText $g20json -WithExe
    [System.IO.File]::WriteAllText((Join-Path (Join-Path $g20ext 'bin') 'foo.exe'), 'not a portable executable', $script:Utf8NoBom)
    $r = Invoke-Jadeer -Arguments @('foo') -Cwd $g20
    Check ($r.ExitCode -eq 3 -and $r.Out.Length -eq 0) 'G-20 non-PE executable => exit 3, stdout empty'
    Check ($r.ErrText.StartsWith("jadeer: error: cannot run CLI extension command 'foo': failed to start: ") -and $r.ErrText.Contains($g20ext) -and ($r.ErrText.TrimEnd("`n") -split "`n").Count -eq 1) 'G-20 single-line start-failure error with exe and manifest paths'

    # =====================================================================
    # G-12: built-ins shadow extension commands silently
    # =====================================================================
    $g12 = New-Dir (Join-Path $script:Root 'g12')
    $g12er = New-Dir (Join-Path $g12 'extensions')
    $g12json = New-ManifestCommands -ExtName 'shadow-ext' -Version '1.0.0' -Commands @('build', 'bar')
    [void](New-Extension -Root $g12er -Dir 'shadow' -ManifestText $g12json -WithExe)
    $r = Invoke-Jadeer -Arguments @('build', '--help') -Cwd $g12
    Check ($r.ExitCode -eq 0 -and $r.Err.Length -eq 0 -and $r.Out.Length -eq $script:BaselineBuildHelpLen -and (Get-Sha256Hex $r.Out) -eq $script:BaselineBuildHelpSha) 'G-12 shadowed build still shows the built-in help byte-for-byte'
    $r = Invoke-Jadeer -Arguments @('bar') -Cwd $g12
    $m = Get-FooMeta $r.Out
    Check ($r.ExitCode -eq 0 -and $r.Err.Length -eq 0 -and $null -ne $m -and $m.ExtCommand -eq 'bar') 'G-12 other command bar in the same manifest still runs'
    $r = Invoke-Jadeer -Arguments @('--help') -Cwd $g12
    $helpText = Get-AsciiText $r.Out
    Check ($r.ExitCode -eq 0 -and $r.Err.Length -eq 0 -and $helpText.Contains("`n  bar - bar fake summary`n") -and -not $helpText.Contains("`n  build - ")) 'G-12 shadowed build omitted from help section, bar listed, no warning'

    # =====================================================================
    # G-16: cross-manifest conflicts
    # =====================================================================
    $g16 = New-Dir (Join-Path $script:Root 'g16')
    $g16work = New-Dir (Join-Path $g16 'work')
    $g16ra = New-Dir (Join-Path $g16 'rootA')
    $g16rb = New-Dir (Join-Path $g16 'rootB')
    $g16ja = New-ManifestCommands -ExtName 'multi-a' -Version '1.0.0' -Commands @('foo', 'onlya')
    $g16jb = New-ManifestCommands -ExtName 'multi-b' -Version '1.0.0' -Commands @('foo', 'onlyb')
    $g16ea = New-Extension -Root $g16ra -Dir 'a' -ManifestText $g16ja -WithExe
    $g16eb = New-Extension -Root $g16rb -Dir 'b' -ManifestText $g16jb -WithExe
    $g16ma = Join-Path $g16ea 'jadeer-cli-extension.json'
    $g16mb = Join-Path $g16eb 'jadeer-cli-extension.json'
    $g16env = @{ JADEER_EXTENSION_PATH = ($g16ra + ';' + $g16rb) }
    $r = Invoke-Jadeer -Arguments @('foo') -Cwd $g16work -Env $g16env
    Check ($r.ExitCode -eq 3 -and $r.Out.Length -eq 0 -and (Test-AsciiEqual $r.Err "jadeer: error: CLI extension command 'foo' is declared by multiple manifests: $g16ma, $g16mb`n")) 'G-16 conflicted command => exit 3 with exact error listing both manifests'
    $r = Invoke-Jadeer -Arguments @('--help') -Cwd $g16work -Env $g16env
    $helpText = Get-AsciiText $r.Out
    Check ($r.ExitCode -eq 0 -and (Test-AsciiEqual $r.Err "jadeer: warning: CLI extension command 'foo' is disabled because it is declared by multiple manifests: $g16ma, $g16mb`n")) 'G-16 help emits the exact conflict warning on stderr'
    Check ($helpText.Contains("`n  onlya - onlya fake summary`n") -and $helpText.Contains("`n  onlyb - onlyb fake summary`n") -and -not $helpText.Contains("`n  foo - ")) 'G-16 help lists onlya/onlyb and omits the conflicted foo'
    $r = Invoke-Jadeer -Arguments @('onlya', '--exit', '7') -Cwd $g16work -Env $g16env
    $m = Get-FooMeta $r.Out
    Check ($r.ExitCode -eq 7 -and $r.Err.Length -eq 0 -and $null -ne $m -and $m.ExtCommand -eq 'onlya') 'G-16 onlya still dispatches (exit 7) with zero core diagnostics'
    $r = Invoke-Jadeer -Arguments @('nope') -Cwd $g16work -Env $g16env
    Check ($r.ExitCode -eq 2 -and $r.Out.Length -eq 0 -and $r.ErrText.StartsWith("jadeer: warning: CLI extension command 'foo' is disabled") -and $r.ErrText.EndsWith("Try 'jadeer --help' for more information.`n")) 'G-16 unknown command prints conflict warning before the usage error'

    # =====================================================================
    # G-14 / G-15 samples: invalid executable and broken JSON manifests
    # =====================================================================
    $g14 = New-Dir (Join-Path $script:Root 'g14')
    $g14er = New-Dir (Join-Path $g14 'extensions')
    $g14json = '{"manifest_version":1,"name":"bad-exe","version":"1.0.0","description":"bad exe","commands":[{"name":"foo","summary":"Bad foo","usage":"jadeer foo","executable":"../x.exe"}]}'
    $g14ext = New-Extension -Root $g14er -Dir 'bad' -ManifestText $g14json -WithExe:$false
    $g14mp = Join-Path $g14ext 'jadeer-cli-extension.json'
    $r = Invoke-Jadeer -Arguments @('--help') -Cwd $g14
    Check ($r.ExitCode -eq 0 -and (Test-BytesEqual $r.Out $cleanHelp)) 'G-14 invalid executable: help unchanged, exit 0'
    Check ($r.ErrText.StartsWith("jadeer: warning: ignoring CLI extension manifest '$g14mp': ") -and ($r.ErrText.TrimEnd("`n") -split "`n").Count -eq 1) 'G-14 invalid executable: single warning with path and reason'
    $r = Invoke-Jadeer -Arguments @('foo') -Cwd $g14
    Check ($r.ExitCode -eq 2 -and $r.Out.Length -eq 0 -and $r.ErrText.StartsWith("jadeer: warning: ignoring CLI extension manifest '$g14mp': ") -and $r.ErrText.EndsWith($unknownUsage)) 'G-14 invalid executable: warning then unknown-subcommand usage error'

    foreach ($badCase in @(
        @{ Tag = 'empty'; Text = '' },
        @{ Tag = 'truncated'; Text = '{"manifest_version":1,"name":"x"' },
        @{ Tag = 'trailing'; Text = (New-ManifestOne) + 'garbage' },
        @{ Tag = 'dupkey'; Text = '{"manifest_version":1,"name":"x","name":"y","version":"1.0.0","description":"d","commands":[{"name":"foo","summary":"F","usage":"jadeer foo","executable":"bin/foo.exe"}]}' },
        @{ Tag = 'ver2'; Text = '{"manifest_version":2,"name":"x","version":"1.0.0","description":"d","commands":[{"name":"foo","summary":"F","usage":"jadeer foo","executable":"bin/foo.exe"}]}' },
        @{ Tag = 'unknown'; Text = '{"manifest_version":1,"name":"x","version":"1.0.0","description":"d","bogus":1,"commands":[{"name":"foo","summary":"F","usage":"jadeer foo","executable":"bin/foo.exe"}]}' }
    )) {
        $cwd = New-Dir (Join-Path $script:Root ('g15-' + $badCase.Tag))
        $er = New-Dir (Join-Path $cwd 'extensions')
        $ext = New-Extension -Root $er -Dir 'bad' -ManifestText $badCase.Text -WithExe:$false
        $mp = Join-Path $ext 'jadeer-cli-extension.json'
        $r = Invoke-Jadeer -Arguments @('--help') -Cwd $cwd
        Check ($r.ExitCode -eq 0 -and (Test-BytesEqual $r.Out $cleanHelp) -and $r.ErrText.StartsWith("jadeer: warning: ignoring CLI extension manifest '$mp': ") -and $r.ErrText.Length -gt ("jadeer: warning: ignoring CLI extension manifest '$mp': ".Length + 1)) "G-15 $($badCase.Tag): help exit 0, baseline stdout, one warning with reason"
    }

    # =====================================================================
    # G-05: no upward search
    # =====================================================================
    $g05 = New-Dir (Join-Path $script:Root 'g05')
    $g05er = New-Dir (Join-Path $g05 'extensions')
    [void](New-Extension -Root $g05er -Dir 'foo' -ManifestText (New-ManifestOne) -WithExe)
    $child = New-Dir (Join-Path $g05 'child')
    $r = Invoke-Jadeer -Arguments @('foo') -Cwd $child
    Check ($r.ExitCode -eq 2 -and $r.Out.Length -eq 0 -and (Test-AsciiEqual $r.Err $unknownUsage)) 'G-05 parent extensions/foo is not found from a child cwd'
    $r = Invoke-Jadeer -Arguments @('--help') -Cwd $child
    Check ($r.ExitCode -eq 0 -and (Test-BytesEqual $r.Out $cleanHelp) -and $r.Err.Length -eq 0) 'G-05 child help has no foo and no warnings'
}
finally {
    if ($Keep) {
        Write-Host ("kept scratch directory: " + $script:Root)
    } else {
        try { Remove-Item -LiteralPath $script:Root -Recurse -Force -ErrorAction SilentlyContinue } catch { }
    }
}

Write-Host ''
Write-Host ("test-jadeer-cli-extension: {0} checks, {1} failed" -f $script:Checks, $script:Failures)
if ($script:Failures -gt 0) {
    Write-Host 'test-jadeer-cli-extension: RESULT FAIL' -ForegroundColor Red
    exit 1
}
Write-Host 'test-jadeer-cli-extension: RESULT PASS' -ForegroundColor Green
exit 0
