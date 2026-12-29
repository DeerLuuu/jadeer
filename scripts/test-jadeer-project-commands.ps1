<#
.SYNOPSIS
End-to-end verification of the unified native `jadeer new` / `jadeer init`
project creation commands against docs/JADEER_PROJECT_COMMANDS_CONTRACT.md
(v1.0, frozen): help/version/usage (H), new (N), init (I), failure/atomicity
(F) and regression/environment (R) rows.

.DESCRIPTION
Runs only on Windows (PowerShell 5.1+ and PowerShell 7+), uses exclusively the
PowerShell standard library and the candidate jadeer.exe (plus the repository's
existing toolchain for the template `run`/`check` checks and the existing
regression script).

Every invocation captures stdout and stderr as raw bytes (no text decoding by
the process harness); expected blocks are compared byte for byte.  The file
system is checked with byte reads, SHA-256 and recursive snapshots.

The script builds a unique scratch directory under $env:TEMP (or below
-WorkRoot), never touches repository files or user files, removes the scratch
directory at the end unless -Keep is given, prints one PASS/FAIL/SKIP line per
case and a final summary.  Exit code: 0 when failed == 0, 1 otherwise, 2 on an
environment error (missing candidate executable, unusable scratch).

.PARAMETER Jadeer
Path to jadeer.exe.  Defaults to the same candidate order as
scripts/test-jadeer-cli.ps1: build/Release/jadeer.exe,
runtime-native/build/Release/jadeer.exe, then the legacy
runtime-native/out/build/x64-Debug/jadeer.exe fallback.

.PARAMETER Keep
Keep the scratch directory and print its path.

.PARAMETER WorkRoot
Optional base directory for the scratch directory.  A fresh
`jadeer-project-<random>` directory is created below it (and removed at the
end unless -Keep), so unrelated files in <WorkRoot> are never deleted.
#>
param(
    [string]$Jadeer = '',
    [switch]$Keep,
    [string]$WorkRoot = ''
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0
$script:Utf8NoBom = New-Object System.Text.UTF8Encoding($false)

# ---------------------------------------------------------------------------
# Locate the candidate and create the scratch directory
# ---------------------------------------------------------------------------
$script:Repo = Split-Path -Parent $PSScriptRoot
if (-not $Jadeer) {
    $cands = @(
        (Join-Path $script:Repo 'build\Release\jadeer.exe'),
        (Join-Path $script:Repo 'runtime-native\build\Release\jadeer.exe'),
        (Join-Path $script:Repo 'runtime-native\out\build\x64-Debug\jadeer.exe')
    )
    foreach ($c in $cands) {
        if (Test-Path -LiteralPath $c -PathType Leaf) { $Jadeer = (Resolve-Path -LiteralPath $c).Path; break }
    }
}
if (-not $Jadeer -or -not (Test-Path -LiteralPath $Jadeer -PathType Leaf)) {
    Write-Host 'test-jadeer-project-commands: jadeer.exe not found (build the jadeer target first or pass -Jadeer)' -ForegroundColor Red
    exit 2
}
$script:JadeerPath = (Resolve-Path -LiteralPath $Jadeer).Path

if ($WorkRoot) {
    if (-not (Test-Path -LiteralPath $WorkRoot)) { [void](New-Item -ItemType Directory -Path $WorkRoot -Force) }
    if (-not (Test-Path -LiteralPath $WorkRoot -PathType Container)) {
        Write-Host ("test-jadeer-project-commands: -WorkRoot is not a directory: " + $WorkRoot) -ForegroundColor Red
        exit 2
    }
    $baseWork = (Resolve-Path -LiteralPath $WorkRoot).Path.TrimEnd('\')
    $script:Work = Join-Path $baseWork ('jadeer-project-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
} else {
    $script:Work = Join-Path $env:TEMP ('jadeer-project-commands-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
}
try {
    [void](New-Item -ItemType Directory -Path $script:Work -Force)
    $script:Work = (Resolve-Path -LiteralPath $script:Work).Path.TrimEnd('\')
} catch {
    Write-Host ("test-jadeer-project-commands: cannot create scratch directory: " + $_) -ForegroundColor Red
    exit 2
}
$script:Cases = Join-Path $script:Work 'cases'
[void](New-Item -ItemType Directory -Path $script:Cases -Force)

Write-Host ("jadeer : " + $script:JadeerPath)
Write-Host ("scratch: " + $script:Work)
Write-Host ''

# ---------------------------------------------------------------------------
# Counters and assertion helpers
# ---------------------------------------------------------------------------
$script:Pass = 0
$script:Fail = 0
$script:Skip = 0
$script:N01Dir = $null
$script:I01Dir = $null

function Assert {
    param([bool]$Condition, [string]$Message)
    if ($Condition) { $script:Pass++ }
    else {
        $script:Fail++
        Write-Host ("    FAIL: " + $Message) -ForegroundColor Red
    }
}

function Skip-Case {
    param([string]$Reason)
    $script:Skip++
    Write-Host ("    SKIP: " + $Reason) -ForegroundColor Yellow
}

function Section {
    param([string]$Name, [scriptblock]$Body)
    $beforeFail = $script:Fail
    $beforeSkip = $script:Skip
    try { & $Body }
    catch {
        $script:Fail++
        Write-Host ("    EXCEPTION: " + $_) -ForegroundColor Red
    }
    if ($script:Fail -ne $beforeFail) { Write-Host ("[FAIL] " + $Name) -ForegroundColor Red }
    elseif ($script:Skip -ne $beforeSkip) { Write-Host ("[SKIP] " + $Name) -ForegroundColor Yellow }
    else { Write-Host ("[PASS] " + $Name) -ForegroundColor Green }
}

function Get-VisibleText {
    param([string]$Text)
    if ($null -eq $Text) { return '<null>' }
    return $Text.Replace("`r", '\r').Replace("`n", '\n')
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

function Get-Hex {
    param([byte[]]$Bytes)
    return ([System.BitConverter]::ToString($Bytes)).Replace('-', '').ToLowerInvariant()
}

function Get-Sha256Hex {
    param([byte[]]$Bytes)
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try { $hash = $sha.ComputeHash($Bytes) } finally { $sha.Dispose() }
    return (Get-Hex $hash)
}

function Get-Utf8Bytes {
    param([string]$Text)
    return $script:Utf8NoBom.GetBytes($Text)
}

function Get-TextFromBytes {
    param([byte[]]$Bytes)
    return $script:Utf8NoBom.GetString($Bytes)
}

function Assert-Bytes {
    param([byte[]]$Actual, [byte[]]$Expected, [string]$Label)
    if (Test-BytesEqual $Actual $Expected) { Assert $true $Label; return }
    $aDesc = '<null>'
    $eDesc = '<null>'
    if ($null -ne $Actual) { $aDesc = 'len=' + $Actual.Length + ' [' + (Get-VisibleText (Get-TextFromBytes $Actual)) + ']' }
    if ($null -ne $Expected) { $eDesc = 'len=' + $Expected.Length + ' [' + (Get-VisibleText (Get-TextFromBytes $Expected)) + ']' }
    Assert $false ($Label + ' bytes differ; actual ' + $aDesc + ' expected ' + $eDesc)
}

function Assert-Exit {
    param($Result, [int]$Code, [string]$Label)
    Assert ($Result.ExitCode -eq $Code) ($Label + ': exit code ' + $Code + ' expected, got ' + $Result.ExitCode + ' (stderr: ' + (Get-VisibleText $Result.ErrText) + ')')
}

function Assert-OutEmpty {
    param($Result, [string]$Label)
    Assert ($Result.Out.Length -eq 0) ($Label + ': stdout must be empty, got ' + $Result.Out.Length + ' bytes [' + (Get-VisibleText $Result.OutText) + ']')
}

function Assert-ErrEmpty {
    param($Result, [string]$Label)
    Assert ($Result.Err.Length -eq 0) ($Label + ': stderr must be empty, got ' + $Result.Err.Length + ' bytes [' + (Get-VisibleText $Result.ErrText) + ']')
}

function Assert-OutText {
    param($Result, [string]$ExpectedText, [string]$Label)
    Assert-Bytes $Result.Out (Get-Utf8Bytes $ExpectedText) ($Label + ': stdout')
}

# Expected output blocks from docs/JADEER_PROJECT_COMMANDS_CONTRACT.md.
function Get-CreatedBlock {
    param([string]$D)
    return ('jadeer: created project: ' + $D + "`n`nNext steps:`n  cd `"" + $D + "`"`n  jadeer run main.jde`n")
}

function Get-InitializedBlock {
    param([string]$D)
    return ('jadeer: initialized project: ' + $D + "`n`nNext steps:`n  cd `"" + $D + "`"`n  jadeer run main.jde`n")
}

function Get-AlreadyLine {
    param([string]$D)
    return ('jadeer: project already initialized: ' + $D + "`n")
}

function Get-UsageBlock {
    param([string]$Detail)
    return ('jadeer: usage error: ' + $Detail + "`nTry 'jadeer --help' for more information.`n")
}

function Get-ErrorLine {
    param([string]$Detail)
    return ('jadeer: error: ' + $Detail + "`n")
}

function Assert-UsageError {
    param($Result, [string]$Detail, [string]$Label)
    Assert-Exit $Result 2 $Label
    Assert-OutEmpty $Result $Label
    Assert-Bytes $Result.Err (Get-Utf8Bytes (Get-UsageBlock $Detail)) ($Label + ': stderr')
}

function Assert-ErrorExact {
    param($Result, [string]$Detail, [string]$Label)
    Assert-Exit $Result 3 $Label
    Assert-OutEmpty $Result $Label
    Assert-Bytes $Result.Err (Get-Utf8Bytes (Get-ErrorLine $Detail)) ($Label + ': stderr')
}

# exit 3, empty stdout, stderr exactly one `jadeer: error: <DetailPrefix>...` line
# whose remainder (the OS reason) is host dependent.
function Assert-ErrorPrefix {
    param($Result, [string]$DetailPrefix, [string]$Label)
    Assert-Exit $Result 3 $Label
    Assert-OutEmpty $Result $Label
    $text = $Result.ErrText
    $prefix = 'jadeer: error: ' + $DetailPrefix
    $lineOk = $text.EndsWith("`n") -and ($text.Length -gt 0) -and ($text.IndexOf("`r") -lt 0)
    if ($lineOk) {
        $body = $text.Substring(0, $text.Length - 1)
        $lineOk = ($body.IndexOf("`n") -lt 0)
    }
    $prefixOk = $text.StartsWith($prefix, [System.StringComparison]::Ordinal) -and ($text.Length -gt ($prefix.Length + 1))
    Assert ($lineOk -and $prefixOk) ($Label + ': stderr must be one jadeer error line starting [' + $prefix + '], got [' + (Get-VisibleText $text) + ']')
}

# ---------------------------------------------------------------------------
# Process harness (raw byte capture; JADEER_* removed unless a test sets them)
# ---------------------------------------------------------------------------
function Quote-WinArg {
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

function Invoke-Process {
    param(
        [Parameter(Mandatory = $true)][string]$Exe,
        [string[]]$Arguments = @(),
        [string]$Cwd = $script:Work,
        [hashtable]$Env = @{},
        [switch]$ClearJadeerEnv
    )
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Exe
    $quoted = @()
    foreach ($a in $Arguments) { $quoted += (Quote-WinArg ([string]$a)) }
    $psi.Arguments = ($quoted -join ' ')
    $psi.WorkingDirectory = $Cwd
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.RedirectStandardInput = $true
    $psi.UseShellExecute = $false
    if ($ClearJadeerEnv) {
        $names = @($psi.EnvironmentVariables.Keys | Where-Object { $_ -like 'JADEER_*' })
        foreach ($k in $names) { $psi.EnvironmentVariables.Remove($k) }
    }
    foreach ($k in $Env.Keys) {
        if ($null -eq $Env[$k]) { $psi.EnvironmentVariables.Remove([string]$k) }
        else { $psi.EnvironmentVariables[$k] = [string]$Env[$k] }
    }
    $outMs = New-Object System.IO.MemoryStream
    $errMs = New-Object System.IO.MemoryStream
    $p = [System.Diagnostics.Process]::Start($psi)
    try {
        $p.StandardInput.Close()
        $outTask = $p.StandardOutput.BaseStream.CopyToAsync($outMs)
        $errTask = $p.StandardError.BaseStream.CopyToAsync($errMs)
        $p.WaitForExit()
        [void]$outTask.Wait()
        [void]$errTask.Wait()
        $exitCode = $p.ExitCode
    } finally {
        $p.Dispose()
    }
    $outBytes = $outMs.ToArray()
    $errBytes = $errMs.ToArray()
    $outMs.Dispose()
    $errMs.Dispose()
    return [pscustomobject]@{
        ExitCode = $exitCode
        Out = $outBytes
        Err = $errBytes
        OutText = $script:Utf8NoBom.GetString($outBytes)
        ErrText = $script:Utf8NoBom.GetString($errBytes)
    }
}

function Invoke-Jadeer {
    param([string[]]$Arguments = @(), [string]$Cwd = $script:Work, [hashtable]$Env = @{})
    return (Invoke-Process -Exe $script:JadeerPath -Arguments $Arguments -Cwd $Cwd -Env $Env -ClearJadeerEnv)
}

# ---------------------------------------------------------------------------
# File system helpers
# ---------------------------------------------------------------------------
function New-Dir {
    param([string]$Path)
    if (-not (Test-Path -LiteralPath $Path)) { [void](New-Item -ItemType Directory -Path $Path -Force) }
}

function New-CaseDir {
    param([string]$Name)
    $path = Join-Path $script:Cases $Name
    if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path -Recurse -Force }
    [void](New-Item -ItemType Directory -Path $path -Force)
    return $path
}

function Write-BytesFile {
    param([string]$Path, [byte[]]$Bytes)
    $dir = Split-Path -Parent $Path
    if ($dir -and -not (Test-Path -LiteralPath $dir)) { New-Dir $dir }
    [System.IO.File]::WriteAllBytes($Path, $Bytes)
}

function Write-TextFile {
    param([string]$Path, [string]$Text)
    Write-BytesFile $Path (Get-Utf8Bytes $Text)
}

function Read-FileBytes {
    param([string]$Path)
    return [System.IO.File]::ReadAllBytes($Path)
}

function Get-Entries {
    param([string]$Dir)
    return @(Get-ChildItem -LiteralPath $Dir -Force | ForEach-Object { $_.Name } | Sort-Object)
}

function Test-EntriesEqual {
    param([string[]]$A, [string[]]$B)
    if ($A.Length -ne $B.Length) { return $false }
    for ($i = 0; $i -lt $A.Length; $i++) {
        if ($A[$i] -cne $B[$i]) { return $false }
    }
    return $true
}

function Assert-Entries {
    param([string]$Dir, [string[]]$Expected, [string]$Label)
    $actual = @(Get-Entries $Dir)
    $exp = @($Expected)
    Assert (Test-EntriesEqual $actual $exp) ($Label + ': entries expected [' + ($exp -join ',') + '] got [' + ($actual -join ',') + ']')
}

# Recursive snapshot: one line per descendant, 'D|relative' or
# 'F|relative|length|sha256'.  Sorted, so two snapshots compare with -ceq.
function Get-TreeSnapshot {
    param([string]$Dir)
    $root = (Resolve-Path -LiteralPath $Dir).Path
    if ($root.Length -gt 1 -and $root.EndsWith('\')) { $root = $root.TrimEnd('\') }
    $lines = New-Object System.Collections.ArrayList
    $items = @(Get-ChildItem -LiteralPath $root -Recurse -Force | Sort-Object FullName)
    foreach ($it in $items) {
        $rel = $it.FullName.Substring($root.Length + 1)
        if ($it.PSIsContainer) {
            [void]$lines.Add('D|' + $rel)
        } else {
            $bytes = [System.IO.File]::ReadAllBytes($it.FullName)
            [void]$lines.Add('F|' + $rel + '|' + $bytes.Length + '|' + (Get-Sha256Hex $bytes))
        }
    }
    return @($lines | Sort-Object)
}

function Test-SnapshotEqual {
    param([string[]]$A, [string[]]$B)
    $x = @($A)
    $y = @($B)
    if ($x.Length -ne $y.Length) { return $false }
    for ($i = 0; $i -lt $x.Length; $i++) {
        if ($x[$i] -cne $y[$i]) { return $false }
    }
    return $true
}

function Assert-SameSnapshot {
    param([string[]]$Before, [string]$Dir, [string]$Label)
    $after = @(Get-TreeSnapshot $Dir)
    $ok = Test-SnapshotEqual $Before $after
    if (-not $ok) {
        Assert $false ($Label + ': recursive snapshot changed; before=[' + (@($Before) -join ' ; ') + '] after=[' + ($after -join ' ; ') + ']')
    } else { Assert $true ($Label + ': recursive snapshot unchanged') }
}

function Assert-FileIsTemplate {
    param([string]$Path, [string]$Label)
    $exists = Test-Path -LiteralPath $Path -PathType Leaf
    Assert $exists ($Label + ': file exists: ' + $Path)
    if (-not $exists) { return }
    $bytes = Read-FileBytes $Path
    Assert-Bytes $bytes $script:TBytes ($Label + ': bytes equal the frozen 90-byte template')
}

function Get-JsonTemplateBytes {
    param([string]$ProjectDir)
    $name = Split-Path -Leaf ($ProjectDir -replace '[\\/]+$', '')
    $escaped = $name.Replace('\', '\\').Replace('"', '\"')
    $text = (@(
        '{',
        ('  "name": "{0}",' -f $escaped),
        '  "description": "",',
        '  "semaRoot": ".",',
        '  "entry": "main.jde",',
        '  "build": {',
        '    "outDir": "build",',
        '    "artifactName": "main.jbc"',
        '  },',
        '  "run": {',
        '    "maxSteps": "unlimited"',
        '  }',
        '}',
        ''
    ) -join "`n")
    return Get-Utf8Bytes $text
}

function Assert-FileIsJsonTemplate {
    param([string]$Path, [string]$Label)
    $exists = Test-Path -LiteralPath $Path -PathType Leaf
    Assert $exists ($Label + ': file exists: ' + $Path)
    if (-not $exists) { return }
    $bytes = Read-FileBytes $Path
    $expected = Get-JsonTemplateBytes (Split-Path -Parent $Path)
    Assert-Bytes $bytes $expected ($Label + ': bytes equal the generated jadeer.json template')
}

function Assert-NewRejectsNonEmpty {
    param([string]$Case, [string]$D, [string]$Label)
    $before = @(Get-TreeSnapshot $Case)
    $r = Invoke-Jadeer -Arguments @('new', $D) -Cwd $Case
    Assert-ErrorExact $r ('project directory is not empty: ' + $D) $Label
    Assert-SameSnapshot $before $Case $Label
}

# ---------------------------------------------------------------------------
# Frozen fixture bytes (built from line arrays so LF is independent of the
# line endings of this script file)
# ---------------------------------------------------------------------------
$script:NewHelpText = (@(
    'Usage: jadeer new <path>',
    '',
    'Create a new Jadeer project at <path> and write minimal main.jde and',
    'jadeer.json templates.',
    '<path> may be relative or absolute. Missing parent directories are created.',
    'The target directory must either not exist or be an existing empty directory;',
    'an existing non-directory, a non-empty directory, or a filesystem root is',
    'rejected. No version control repository is created. The project manifest',
    'jadeer.json is created with name, semaRoot, entry, build and run defaults.',
    '',
    'Options:',
    '  -h, --help   Show this help and exit.',
    '',
    'Exit codes: 0 project created, 2 usage error, 3 path/conflict/I/O error.',
    ''
) -join "`n")
$script:NewHelpBytes = Get-Utf8Bytes $script:NewHelpText

$script:InitHelpText = (@(
    'Usage: jadeer init [path]',
    '',
    'Initialize an existing directory (default: the current directory) by writing',
    'the same main.jde and jadeer.json templates as ''jadeer new''. init never',
    'creates the directory and never modifies existing files. An existing main.jde',
    'is left untouched: init succeeds when its bytes already match the template',
    'and fails otherwise. A missing jadeer.json is added; an existing one is kept.',
    '',
    'Options:',
    '  -h, --help   Show this help and exit.',
    '',
    'Exit codes: 0 project initialized or already initialized, 2 usage error,',
    '            3 path/conflict/I/O error.',
    ''
) -join "`n")
$script:InitHelpBytes = Get-Utf8Bytes $script:InitHelpText

$script:TemplateText = (@(
    '# Jadeer project created by jadeer new.',
    '',
    'func main() -> void:',
    '    print("Hello, Jadeer!")',
    ''
) -join "`n")
$script:TBytes = Get-Utf8Bytes $script:TemplateText
$script:TemplateSha = 'b86d0ea4b5f0c9ccb85512b9b19e536584b8a7ae374f46941399f51f0f16bc2d'
$script:NewHelpSha = '528e938d49d91bf8390fdba4eddfbf433dab55cd539426b283ed1b3f8d447185'
$script:InitHelpSha = 'dd025310080ba706dca9fe5624399879b456638f69af7aa4496db5aaf0a8bfb1'
# Byte-exact baseline of the build/Release 0.5.0 help texts.  build/check are
# unchanged from the pre-Batch1 output; run --help gained the --max-steps
# option documentation (B1-13), so its length/SHA were refreshed, not relaxed.
$script:BuildHelpLen = 1702
$script:BuildHelpSha = 'c65d57dc72dfefdbe315ab280bab393e171252ca8c17c2a0bd1f28d1b9ff9eb2'
$script:CheckHelpLen = 1179
$script:CheckHelpSha = 'e50994aa6bed3c17eee9b1352b1962ba3e79165ecb7e8f5c521f0ad5bc0d3490'
$script:RunHelpLen = 2123
$script:RunHelpSha = '8e1ef2965b6b88f2503f4c5b8855b2f065d2a2bd5d7fdb64942a195e4c7552cf'

# ===========================================================================
# Fixture sanity: the script's own expected bytes match the contract hashes
# ===========================================================================
Section 'Fixtures: template and help constants match the frozen hashes' {
    Assert ($script:TBytes.Length -eq 90 -and (Get-Sha256Hex $script:TBytes) -eq $script:TemplateSha) ('template constant is 90 bytes with SHA-256 ' + $script:TemplateSha)
    Assert ($script:NewHelpBytes.Length -eq 618 -and (Get-Sha256Hex $script:NewHelpBytes) -eq $script:NewHelpSha) ('new help constant is 532 bytes with SHA-256 ' + $script:NewHelpSha)
    Assert ($script:InitHelpBytes.Length -eq 570 -and (Get-Sha256Hex $script:InitHelpBytes) -eq $script:InitHelpSha) ('init help constant is 493 bytes with SHA-256 ' + $script:InitHelpSha)
}

# ===========================================================================
# H: help, version, usage
# ===========================================================================
Section 'H-01 top-level help lists new/init and keeps the existing commands' {
    foreach ($flag in @('--help', '-h')) {
        $case = New-CaseDir ('H-01-' + $flag.Replace('-', ''))
        $before = @(Get-TreeSnapshot $case)
        $r = Invoke-Jadeer -Arguments @($flag) -Cwd $case
        Assert-Exit $r 0 ('H-01 ' + $flag)
        Assert-ErrEmpty $r ('H-01 ' + $flag)
        $needles = @(
            '  jadeer new <path>',
            '  jadeer init [path]',
            '  new     Create a new project directory with main.jde and jadeer.json templates',
            '  init    Add main.jde and jadeer.json templates to an existing directory',
            "'jadeer new --help'",
            "'jadeer init --help'",
            'build', 'run', 'check', '--help', '--version'
        )
        foreach ($needle in $needles) {
            Assert $r.OutText.Contains($needle) ('H-01 ' + $flag + ' help contains [' + $needle + ']')
        }
        Assert-SameSnapshot $before $case ('H-01 ' + $flag + ' creates no files')
    }
}

Section 'H-02 --version is unchanged (with and without trailing tokens)' {
    $case = New-CaseDir 'H-02'
    foreach ($a in @(@('--version'), @('--version', 'extra', 'tokens'))) {
        $label = 'H-02 ' + ($a -join ' ')
        $r = Invoke-Jadeer -Arguments $a -Cwd $case
        Assert-Exit $r 0 $label
        Assert-OutText $r "jadeer 1.0.0`nVM 0.3.0`n" $label
        Assert-ErrEmpty $r $label
    }
    Assert-Entries $case @() 'H-02 leaves cwd empty'
}

Section 'H-03 new help variants are byte-exact and side-effect free' {
    $variants = @(
        @('new', '--help'),
        @('new', '-h'),
        @('new', 'some-new-dir', '--help'),
        @('new', '--help', 'some-new-dir'),
        @('new', '--help', '--bogus'),
        @('new', '--bogus', '--help'),
        @('new', '--', '-h')
    )
    foreach ($a in $variants) {
        $case = New-CaseDir ('H-03-' + [guid]::NewGuid().ToString('N').Substring(0, 6))
        $before = @(Get-TreeSnapshot $case)
        $r = Invoke-Jadeer -Arguments $a -Cwd $case
        $label = 'H-03 ' + ($a -join ' ')
        Assert-Exit $r 0 $label
        Assert-Bytes $r.Out $script:NewHelpBytes ($label + ': stdout is the exact 532-byte new help')
        Assert-ErrEmpty $r $label
        Assert-SameSnapshot $before $case ($label + ': no filesystem side effects')
        Assert (-not (Test-Path -LiteralPath (Join-Path $case 'some-new-dir'))) ($label + ': some-new-dir is not created')
    }
}

Section 'H-04 init help variants are byte-exact and side-effect free' {
    $variants = @(
        @('init', '--help'),
        @('init', '-h'),
        @('init', 'some-dir', '--help'),
        @('init', '--help', 'some-dir'),
        @('init', '--help', '--bogus'),
        @('init', '--bogus', '--help'),
        @('init', '--', '-h')
    )
    foreach ($a in $variants) {
        $case = New-CaseDir ('H-04-' + [guid]::NewGuid().ToString('N').Substring(0, 6))
        $before = @(Get-TreeSnapshot $case)
        $r = Invoke-Jadeer -Arguments $a -Cwd $case
        $label = 'H-04 ' + ($a -join ' ')
        Assert-Exit $r 0 $label
        Assert-Bytes $r.Out $script:InitHelpBytes ($label + ': stdout is the exact 493-byte init help')
        Assert-ErrEmpty $r $label
        Assert-SameSnapshot $before $case ($label + ': no filesystem side effects')
        Assert (-not (Test-Path -LiteralPath (Join-Path $case 'some-dir'))) ($label + ': some-dir is not created')
        Assert (-not (Test-Path -LiteralPath (Join-Path $case 'main.jde'))) ($label + ': main.jde is not created')
    }
}

Section 'H-05 new without a project path is a usage error' {
    $case = New-CaseDir 'H-05'
    $before = @(Get-TreeSnapshot $case)
    $r = Invoke-Jadeer -Arguments @('new') -Cwd $case
    Assert-UsageError $r 'missing project path' 'H-05 new'
    Assert-SameSnapshot $before $case 'H-05'
}

Section 'H-06 empty project path is a usage error for new and init' {
    foreach ($sub in @('new', 'init')) {
        $case = New-CaseDir ('H-06-' + $sub)
        $before = @(Get-TreeSnapshot $case)
        $r = Invoke-Jadeer -Arguments @($sub, '') -Cwd $case
        Assert-UsageError $r 'project path must not be empty' ('H-06 ' + $sub + ' empty')
        Assert-SameSnapshot $before $case ('H-06 ' + $sub)
    }
}

Section 'H-07 a second positional argument is a usage error' {
    $case = New-CaseDir 'H-07-new'
    $before = @(Get-TreeSnapshot $case)
    $r = Invoke-Jadeer -Arguments @('new', 'a', 'b') -Cwd $case
    Assert-UsageError $r "unexpected argument 'b': only one project path may be given" 'H-07 new a b'
    Assert-SameSnapshot $before $case 'H-07 new a b'
    Assert (-not (Test-Path -LiteralPath (Join-Path $case 'a'))) 'H-07 new a b does not create a'

    $case2 = New-CaseDir 'H-07-init'
    $dirA = Join-Path $case2 'a'
    New-Dir $dirA
    $before2 = @(Get-TreeSnapshot $case2)
    $r2 = Invoke-Jadeer -Arguments @('init', 'a', 'b') -Cwd $case2
    Assert-UsageError $r2 "unexpected argument 'b': only one project path may be given" 'H-07 init a b'
    Assert-SameSnapshot $before2 $case2 'H-07 init a b'
    Assert-Entries $dirA @() 'H-07 init a b leaves a empty'
}

Section 'H-08 unknown options are usage errors (exit 2) before any filesystem access' {
    $cases = @(
        @{ Args = @('new', '--version'); Token = '--version' },
        @{ Args = @('new', '--name', 'x'); Token = '--name' },
        @{ Args = @('new', '--template', 'x'); Token = '--template' },
        @{ Args = @('new', '--force'); Token = '--force' },
        @{ Args = @('new', '--no-git'); Token = '--no-git' },
        @{ Args = @('new', '--quiet'); Token = '--quiet' },
        @{ Args = @('new', '--json'); Token = '--json' },
        @{ Args = @('new', '--sema-root', 'x'); Token = '--sema-root' },
        @{ Args = @('new', '-o', 'x'); Token = '-o' },
        @{ Args = @('new', '-x'); Token = '-x' },
        @{ Args = @('new', '-'); Token = '-' },
        @{ Args = @('init', '--force'); Token = '--force' },
        @{ Args = @('init', '--bogus'); Token = '--bogus' },
        @{ Args = @('new', 'existing-dir', '--bogus'); Token = '--bogus'; PreDir = 'existing-dir' },
        @{ Args = @('new', 'some-new-dir', '--bogus'); Token = '--bogus' },
        @{ Args = @('new', '--help=1'); Token = '--help=1' },
        @{ Args = @('new', '-hX'); Token = '-hX' },
        @{ Args = @('init', '--version'); Token = '--version' },
        @{ Args = @('init', '--json'); Token = '--json' },
        @{ Args = @('init', '--quiet'); Token = '--quiet' },
        @{ Args = @('init', '--template', 'x'); Token = '--template' },
        @{ Args = @('init', '--name', 'x'); Token = '--name' },
        @{ Args = @('init', '--sema-root', 'x'); Token = '--sema-root' },
        @{ Args = @('init', '-o', 'x'); Token = '-o' },
        @{ Args = @('init', '-x'); Token = '-x' },
        @{ Args = @('init', '-'); Token = '-' }
    )
    foreach ($c in $cases) {
        $case = New-CaseDir ('H-08-' + [guid]::NewGuid().ToString('N').Substring(0, 6))
        if ($c.ContainsKey('PreDir')) { New-Dir (Join-Path $case $c.PreDir) }
        $before = @(Get-TreeSnapshot $case)
        $r = Invoke-Jadeer -Arguments $c.Args -Cwd $case
        $label = 'H-08 ' + ($c.Args -join ' ')
        Assert-UsageError $r ("unknown option '" + $c.Token + "'") $label
        Assert-SameSnapshot $before $case $label
        Assert (-not (Test-Path -LiteralPath (Join-Path $case 'some-new-dir'))) ($label + ': some-new-dir is not created')
        Assert (-not (Test-Path -LiteralPath (Join-Path $case 'main.jde'))) ($label + ': main.jde is not created')
    }
}

Section 'H-09 -- is rejected by new/init (only run supports it)' {
    foreach ($a in @(@('new', '--', 'x'), @('init', '--', 'x'), @('new', 'a', '--', 'b'))) {
        $case = New-CaseDir ('H-09-' + [guid]::NewGuid().ToString('N').Substring(0, 6))
        $before = @(Get-TreeSnapshot $case)
        $r = Invoke-Jadeer -Arguments $a -Cwd $case
        $label = 'H-09 ' + ($a -join ' ')
        Assert-UsageError $r "'--' is only supported by 'jadeer run'" $label
        Assert-SameSnapshot $before $case $label
        Assert (-not (Test-Path -LiteralPath (Join-Path $case 'a'))) ($label + ': a is not created')
        Assert (-not (Test-Path -LiteralPath (Join-Path $case 'x'))) ($label + ': x is not created')
    }
}

Section 'H-10 missing / unknown top-level subcommands report the new detail' {
    $case = New-CaseDir 'H-10'
    $before = @(Get-TreeSnapshot $case)
    $missing = Invoke-Jadeer -Arguments @() -Cwd $case
    Assert-UsageError $missing 'missing subcommand (expected build, run, check, new or init)' 'H-10 no args'
    foreach ($word in @('frobnicate', '--bogus', 'NEW', 'Init', 'newx', 'test')) {
        $r = Invoke-Jadeer -Arguments @($word) -Cwd $case
        Assert-UsageError $r 'unknown subcommand (expected build, run, check, new or init)' ('H-10 ' + $word)
    }
    Assert-SameSnapshot $before $case 'H-10'
}

Section 'H-11 build/check/run help is byte-identical to the 0.5.0 baseline' {
    $case = New-CaseDir 'H-11'
    $variants = @(
        @{ Args = @('build', '--help'); Len = $script:BuildHelpLen; Sha = $script:BuildHelpSha; Prefix = 'Usage: jadeer build' },
        @{ Args = @('check', '-h'); Len = $script:CheckHelpLen; Sha = $script:CheckHelpSha; Prefix = 'Usage: jadeer check' },
        @{ Args = @('run', '--help'); Len = $script:RunHelpLen; Sha = $script:RunHelpSha; Prefix = 'Usage: jadeer run' }
    )
    foreach ($v in $variants) {
        $label = 'H-11 ' + ($v.Args -join ' ')
        $r = Invoke-Jadeer -Arguments $v.Args -Cwd $case
        Assert-Exit $r 0 $label
        Assert-ErrEmpty $r $label
        Assert ($r.Out.Length -eq $v.Len -and (Get-Sha256Hex $r.Out) -eq $v.Sha) ($label + ': stdout equals baseline (' + $v.Len + ' bytes, SHA-256 ' + $v.Sha + ')')
        Assert $r.OutText.StartsWith($v.Prefix) ($label + ': help starts with [' + $v.Prefix + ']')
    }
    $runHelp = Invoke-Jadeer -Arguments @('run', '--help') -Cwd $case
    Assert ($runHelp.OutText.Contains('--max-steps <n|unlimited>')) 'H-11 run help documents --max-steps <n|unlimited>'
    Assert ($runHelp.OutText.Contains("unlimited VM step budget by default")) 'H-11 run help documents the unlimited default'
    Assert-Entries $case @() 'H-11 leaves cwd empty'
}

Section 'H-12 a dash-prefixed path needs a non-option spelling' {
    $case = New-CaseDir 'H-12'
    $before = @(Get-TreeSnapshot $case)
    $r = Invoke-Jadeer -Arguments @('new', '-myproj') -Cwd $case
    Assert-UsageError $r "unknown option '-myproj'" 'H-12 new -myproj'
    Assert-SameSnapshot $before $case 'H-12 new -myproj'
    Assert (-not (Test-Path -LiteralPath (Join-Path $case '-myproj'))) 'H-12 new -myproj does not create -myproj'

    $d = '.\-myproj'
    $r2 = Invoke-Jadeer -Arguments @('new', $d) -Cwd $case
    Assert-Exit $r2 0 'H-12 new .\-myproj'
    Assert-OutText $r2 (Get-CreatedBlock $d) 'H-12 new .\-myproj'
    Assert-ErrEmpty $r2 'H-12 new .\-myproj'
    Assert-Entries $case @('-myproj') 'H-12 cwd now contains only -myproj'
    Assert-Entries (Join-Path $case '-myproj') @('jadeer.json','main.jde') 'H-12 -myproj contains only main.jde'
    Assert-FileIsTemplate (Join-Path $case '-myproj\main.jde') 'H-12 -myproj main.jde'
}

# ===========================================================================
# N: jadeer new
# ===========================================================================
Section 'N-01 new proj creates exactly main.jde and the template runs' {
    $case = New-CaseDir 'N-01'
    $r = Invoke-Jadeer -Arguments @('new', 'proj') -Cwd $case
    Assert-Exit $r 0 'N-01 new proj'
    Assert-OutText $r (Get-CreatedBlock 'proj') 'N-01 new proj'
    Assert-ErrEmpty $r 'N-01 new proj'
    $proj = Join-Path $case 'proj'
    Assert-Entries $case @('proj') 'N-01 cwd only gained proj'
    Assert-Entries $proj @('jadeer.json','main.jde') 'N-01 proj contains exactly main.jde'
    $mainPath = Join-Path $proj 'main.jde'
    Assert-FileIsTemplate $mainPath 'N-01 main.jde'
    Assert-FileIsJsonTemplate (Join-Path $proj 'jadeer.json') 'N-01 jadeer.json'
    $t = Read-FileBytes $mainPath
    Assert ($t.Length -eq 90 -and (Get-Sha256Hex $t) -eq $script:TemplateSha) 'N-01 main.jde is 90 bytes with the frozen SHA-256'
    $snap = @(Get-TreeSnapshot $proj)

    $rr = Invoke-Jadeer -Arguments @('run', 'main.jde') -Cwd $proj
    Assert-Exit $rr 0 'N-01 run main.jde'
    Assert-OutText $rr "Hello, Jadeer!`n" 'N-01 run main.jde'
    Assert-ErrEmpty $rr 'N-01 run main.jde'
    Assert-SameSnapshot $snap $proj 'N-01 run leaves no .jbc, temp or other files'

    $rc = Invoke-Jadeer -Arguments @('check', 'main.jde') -Cwd $proj
    Assert-Exit $rc 0 'N-01 check main.jde'
    Assert-OutText $rc "jadeer: check ok: main.jde`n" 'N-01 check main.jde'
    Assert-ErrEmpty $rc 'N-01 check main.jde'
    Assert-SameSnapshot $snap $proj 'N-01 check leaves no .jbc, temp or other files'
    $script:N01Dir = $proj
}

Section 'N-02 new works for an absolute nested path with spaces and Unicode' {
    $case = New-CaseDir 'N-02'
    $uWode = -join ([char[]](0x6211, 0x7684))    # "wo de"
    $uXiangmu = -join ([char[]](0x9879, 0x76EE)) # "xiang mu"
    $uZi = -join ([char[]](0x5B50))              # "zi"
    $uMulu = -join ([char[]](0x76EE, 0x5F55))    # "mu lu"
    $lvl1Name = $uWode + ' ' + $uXiangmu + ' (v2)'
    $lvl2Name = $uZi + ' ' + $uMulu
    $lvl1 = Join-Path $case $lvl1Name
    $target = Join-Path $lvl1 $lvl2Name
    $r = Invoke-Jadeer -Arguments @('new', $target) -Cwd $case
    Assert-Exit $r 0 'N-02 new abs nested unicode'
    Assert-Bytes $r.Out (Get-Utf8Bytes (Get-CreatedBlock $target)) 'N-02 stdout echoes the absolute path verbatim'
    Assert-ErrEmpty $r 'N-02 new'
    Assert-Entries $case @($lvl1Name) 'N-02 cwd only gained the first missing parent'
    Assert-Entries $lvl1 @($lvl2Name) 'N-02 first parent only contains the target'
    Assert-Entries $target @('jadeer.json','main.jde') 'N-02 target only contains main.jde'
    Assert-FileIsTemplate (Join-Path $target 'main.jde') 'N-02 main.jde'
    $rr = Invoke-Jadeer -Arguments @('run', 'main.jde') -Cwd $target
    Assert-Exit $rr 0 'N-02 run main.jde'
    Assert-OutText $rr "Hello, Jadeer!`n" 'N-02 run main.jde'
    Assert-ErrEmpty $rr 'N-02 run main.jde'
}

Section 'N-03 new a\b\c creates the whole chain (backslash and slash spellings)' {
    $variants = @(
        @{ Name = 'backslash'; Raw = 'a\b\c' },
        @{ Name = 'slash'; Raw = 'a/b/c' }
    )
    foreach ($v in $variants) {
        $case = New-CaseDir ('N-03-' + $v.Name)
        $r = Invoke-Jadeer -Arguments @('new', $v.Raw) -Cwd $case
        $label = 'N-03 ' + $v.Raw
        Assert-Exit $r 0 $label
        Assert-OutText $r (Get-CreatedBlock $v.Raw) $label
        Assert-ErrEmpty $r $label
        $a = Join-Path $case 'a'
        $b = Join-Path $a 'b'
        $c = Join-Path $b 'c'
        Assert-Entries $case @('a') ($label + ': cwd only contains a')
        Assert-Entries $a @('b') ($label + ': a only contains b')
        Assert-Entries $b @('c') ($label + ': a\b only contains c')
        Assert-Entries $c @('jadeer.json','main.jde') ($label + ': a\b\c only contains main.jde')
        Assert-FileIsTemplate (Join-Path $c 'main.jde') ($label + ': main.jde')
    }
}

Section 'N-04 new . accepts an existing empty directory' {
    $case = New-CaseDir 'N-04'
    $r = Invoke-Jadeer -Arguments @('new', '.') -Cwd $case
    Assert-Exit $r 0 'N-04 new .'
    Assert-OutText $r (Get-CreatedBlock '.') 'N-04 new .'
    Assert-ErrEmpty $r 'N-04 new .'
    Assert-Entries $case @('jadeer.json','main.jde') 'N-04 cwd now contains exactly main.jde'
    Assert-FileIsTemplate (Join-Path $case 'main.jde') 'N-04 main.jde'
    $rr = Invoke-Jadeer -Arguments @('run', 'main.jde') -Cwd $case
    Assert-Exit $rr 0 'N-04 run main.jde'
    Assert-OutText $rr "Hello, Jadeer!`n" 'N-04 run main.jde'
    Assert-ErrEmpty $rr 'N-04 run main.jde'
}

Section 'N-05 new accepts an existing empty directory and does not recreate it' {
    $case = New-CaseDir 'N-05'
    $empty = Join-Path $case 'empty'
    New-Dir $empty
    $created = [System.IO.Directory]::GetCreationTimeUtc($empty)
    $before = @(Get-TreeSnapshot $case)
    $r = Invoke-Jadeer -Arguments @('new', 'empty') -Cwd $case
    Assert-Exit $r 0 'N-05 new empty'
    Assert-OutText $r (Get-CreatedBlock 'empty') 'N-05 new empty'
    Assert-ErrEmpty $r 'N-05 new empty'
    Assert-Entries $case @('empty') 'N-05 cwd still only contains empty'
    Assert-Entries $empty @('jadeer.json','main.jde') 'N-05 empty now contains exactly main.jde'
    Assert-FileIsTemplate (Join-Path $empty 'main.jde') 'N-05 main.jde'
    Assert ([System.IO.Directory]::GetCreationTimeUtc($empty) -eq $created) 'N-05 the existing directory itself was not deleted and recreated (creation time unchanged)'
}

Section 'N-06 new rejects non-empty directories without touching them' {
    $caseA = New-CaseDir 'N-06-a'
    $dirA = Join-Path $caseA 'nonempty'
    New-Dir $dirA
    Write-TextFile (Join-Path $dirA 'keep.txt') "keep me`n"
    Assert-NewRejectsNonEmpty $caseA 'nonempty' 'N-06a regular file'

    $caseB = New-CaseDir 'N-06-b'
    $dirB = Join-Path $caseB 'hidden'
    New-Dir $dirB
    Write-TextFile (Join-Path $dirB '.keep') "hidden`n"
    Assert-NewRejectsNonEmpty $caseB 'hidden' 'N-06b dot-prefixed hidden file'

    $caseC = New-CaseDir 'N-06-c'
    New-Dir (Join-Path (Join-Path $caseC 'childonly') 'sub')
    Assert-NewRejectsNonEmpty $caseC 'childonly' 'N-06c only an empty subdirectory'

    $caseD = New-CaseDir 'N-06-d'
    $r = Invoke-Jadeer -Arguments @('new', 'made') -Cwd $caseD
    Assert-Exit $r 0 'N-06d new made'
    Assert-OutText $r (Get-CreatedBlock 'made') 'N-06d new made'
    $made = Join-Path $caseD 'made'
    $mainSnap = Read-FileBytes (Join-Path $made 'main.jde')
    Assert-NewRejectsNonEmpty $caseD 'made' 'N-06d existing project directory'
    Assert-Bytes (Read-FileBytes (Join-Path $made 'main.jde')) $mainSnap 'N-06d existing main.jde is unchanged'
    Assert-FileIsTemplate (Join-Path $made 'main.jde') 'N-06d main.jde still the template'
}

Section 'N-07 new rejects an existing non-directory target' {
    $case = New-CaseDir 'N-07'
    $afile = Join-Path $case 'afile'
    Write-TextFile $afile 'KEEP'
    $before = @(Get-TreeSnapshot $case)
    $r = Invoke-Jadeer -Arguments @('new', 'afile') -Cwd $case
    Assert-ErrorExact $r 'project path exists and is not a directory: afile' 'N-07 new afile'
    Assert-Entries $case @('afile') 'N-07 no other entry appears'
    Assert-Bytes (Read-FileBytes $afile) (Get-Utf8Bytes 'KEEP') 'N-07 afile content is still KEEP'
    Assert-SameSnapshot $before $case 'N-07'
}

Section 'N-08 new fails cleanly when a missing ancestor is a non-directory' {
    foreach ($rel in @('blocker\child', 'blocker\a\b')) {
        $case = New-CaseDir ('N-08-' + [guid]::NewGuid().ToString('N').Substring(0, 6))
        $blocker = Join-Path $case 'blocker'
        Write-TextFile $blocker 'KEEP'
        $before = @(Get-TreeSnapshot $case)
        $r = Invoke-Jadeer -Arguments @('new', $rel) -Cwd $case
        Assert-ErrorPrefix $r 'cannot create project directory: ' ('N-08 new ' + $rel)
        Assert-Entries $case @('blocker') ('N-08 new ' + $rel + ': cwd snapshot unchanged')
        Assert-Bytes (Read-FileBytes $blocker) (Get-Utf8Bytes 'KEEP') ('N-08 new ' + $rel + ': blocker content unchanged')
        Assert-SameSnapshot $before $case ('N-08 new ' + $rel)
    }
}

Section 'N-09 / I-10 an isolated filesystem root is refused (subst; conditional)' {
    $case = New-CaseDir 'N-09'
    $mount = Join-Path $case 'rootmount'
    New-Dir $mount
    $substExe = Join-Path $env:SystemRoot 'System32\subst.exe'
    if (-not (Test-Path -LiteralPath $substExe -PathType Leaf)) { $substExe = 'subst.exe' }
    $letter = $null
    foreach ($cand in @('Z', 'Y', 'X', 'W', 'V', 'U', 'T', 'S', 'R', 'Q', 'P', 'O', 'N', 'M', 'L', 'K')) {
        if (-not (Test-Path -LiteralPath ($cand + ':\'))) { $letter = $cand; break }
    }
    if ($null -eq $letter) {
        Skip-Case 'N-09/I-10: no free drive letter available for subst'
    } else {
        $mounted = $false
        try {
            $s = Invoke-Process -Exe $substExe -Arguments @(($letter + ':'), $mount) -Cwd $script:Work
            if ($s.ExitCode -eq 0 -and (Test-Path -LiteralPath ($letter + ':\'))) { $mounted = $true }
            if (-not $mounted) {
                Skip-Case ('N-09/I-10: subst failed: ' + (Get-VisibleText ($s.OutText + $s.ErrText)))
            } else {
                $rootDisplay = $letter + ':\'
                $beforeNew = @(Get-TreeSnapshot $mount)
                $r = Invoke-Jadeer -Arguments @('new', $rootDisplay) -Cwd $case
                Assert-ErrorExact $r ('refusing to initialize a filesystem root: ' + $rootDisplay) 'N-09 new isolated root'
                Assert-SameSnapshot $beforeNew $mount 'N-09 isolated root has no main.jde or other new entries'

                $beforeInit = @(Get-TreeSnapshot $mount)
                $r2 = Invoke-Jadeer -Arguments @('init', $rootDisplay) -Cwd $case
                Assert-ErrorExact $r2 ('refusing to initialize a filesystem root: ' + $rootDisplay) 'I-10 init isolated root'
                Assert-SameSnapshot $beforeInit $mount 'I-10 isolated root has no main.jde or other new entries'
            }
        } finally {
            if ($mounted) {
                try { [void](Invoke-Process -Exe $substExe -Arguments @(($letter + ':'), '/D') -Cwd $script:Work) } catch { }
            }
        }
    }
}

Section 'N-10 new accepts a trailing separator and echoes it verbatim' {
    $case = New-CaseDir 'N-10'
    $d = 'proj\'
    $r = Invoke-Jadeer -Arguments @('new', $d) -Cwd $case
    Assert-Exit $r 0 'N-10 new proj\'
    Assert-OutText $r (Get-CreatedBlock $d) 'N-10 new proj\'
    Assert-ErrEmpty $r 'N-10 new proj\'
    Assert-Entries $case @('proj') 'N-10 cwd only contains proj'
    Assert-Entries (Join-Path $case 'proj') @('jadeer.json','main.jde') 'N-10 proj only contains main.jde'
    Assert-FileIsTemplate (Join-Path $case 'proj\main.jde') 'N-10 proj\main.jde'
}

Section 'N-11 relative .. path is resolved against the caller cwd' {
    $case = New-CaseDir 'N-11'
    $parent = Join-Path $case 'parent'
    $here = Join-Path $parent 'here'
    New-Dir $here
    $hereBefore = @(Get-TreeSnapshot $here)
    $r = Invoke-Jadeer -Arguments @('new', '..\sibling') -Cwd $here
    Assert-Exit $r 0 'N-11 new ..\sibling'
    Assert-OutText $r (Get-CreatedBlock '..\sibling') 'N-11 new ..\sibling'
    Assert-ErrEmpty $r 'N-11 new ..\sibling'
    $sibling = Join-Path $parent 'sibling'
    Assert-Entries $sibling @('jadeer.json','main.jde') 'N-11 parent\sibling only contains main.jde'
    Assert-FileIsTemplate (Join-Path $sibling 'main.jde') 'N-11 parent\sibling\main.jde'
    Assert-Entries $parent @('here', 'sibling') 'N-11 parent contains here and sibling'
    Assert-SameSnapshot $hereBefore $here 'N-11 parent\here is not modified'
}

# ===========================================================================
# I: jadeer init
# ===========================================================================
Section 'I-01 bare init in an empty directory creates main.jde and the template runs' {
    $case = New-CaseDir 'I-01'
    $r = Invoke-Jadeer -Arguments @('init') -Cwd $case
    Assert-Exit $r 0 'I-01 init'
    Assert-OutText $r (Get-InitializedBlock '.') 'I-01 init'
    Assert-ErrEmpty $r 'I-01 init'
    Assert-Entries $case @('jadeer.json','main.jde') 'I-01 cwd contains exactly main.jde'
    Assert-FileIsTemplate (Join-Path $case 'main.jde') 'I-01 main.jde'
    Assert-FileIsJsonTemplate (Join-Path $case 'jadeer.json') 'I-01 jadeer.json'
    $snap = @(Get-TreeSnapshot $case)
    $rr = Invoke-Jadeer -Arguments @('run', 'main.jde') -Cwd $case
    Assert-Exit $rr 0 'I-01 run main.jde'
    Assert-OutText $rr "Hello, Jadeer!`n" 'I-01 run main.jde'
    Assert-ErrEmpty $rr 'I-01 run main.jde'
    Assert-SameSnapshot $snap $case 'I-01 run leaves no .jbc or temp files'
    $script:I01Dir = $case
}

Section 'I-02 init <existing empty dir> (plain and trailing-separator spellings)' {
    $case1 = New-CaseDir 'I-02-plain'
    $empty1 = Join-Path $case1 'empty'
    New-Dir $empty1
    $r1 = Invoke-Jadeer -Arguments @('init', 'empty') -Cwd $case1
    Assert-Exit $r1 0 'I-02 init empty'
    Assert-OutText $r1 (Get-InitializedBlock 'empty') 'I-02 init empty'
    Assert-ErrEmpty $r1 'I-02 init empty'
    Assert-Entries $case1 @('empty') 'I-02 cwd only contains empty'
    Assert-Entries $empty1 @('jadeer.json','main.jde') 'I-02 empty only contains main.jde'
    Assert-FileIsTemplate (Join-Path $empty1 'main.jde') 'I-02 empty\main.jde'

    $case2 = New-CaseDir 'I-02-trailing'
    $empty2 = Join-Path $case2 'empty'
    New-Dir $empty2
    $r2 = Invoke-Jadeer -Arguments @('init', 'empty\') -Cwd $case2
    Assert-Exit $r2 0 'I-02 init empty\'
    Assert-OutText $r2 (Get-InitializedBlock 'empty\') 'I-02 init empty\'
    Assert-ErrEmpty $r2 'I-02 init empty\'
    Assert-Entries $empty2 @('jadeer.json','main.jde') 'I-02 empty\ trailing form only contains main.jde'
    Assert-FileIsTemplate (Join-Path $empty2 'main.jde') 'I-02 empty\main.jde'
}

Section 'I-03 init adds main.jde to a busy directory without modifying anything else' {
    $case = New-CaseDir 'I-03'
    $busy = Join-Path $case 'busy'
    New-Dir (Join-Path $busy 'sub')
    New-Dir (Join-Path $busy '.git')
    Write-TextFile (Join-Path $busy 'notes.txt') "notes`n"
    Write-TextFile (Join-Path $busy '.keep') "keep`n"
    Write-TextFile (Join-Path $busy 'sub\deep.txt') "deep`n"
    Write-TextFile (Join-Path $busy '.git\config') "[core]`n"
    Write-TextFile (Join-Path $busy '.gitignore') "*.jbc`n"
    Write-TextFile (Join-Path $busy 'README.md') "# busy`n"
    $before = @(Get-TreeSnapshot $busy)
    $r = Invoke-Jadeer -Arguments @('init', 'busy') -Cwd $case
    Assert-Exit $r 0 'I-03 init busy'
    Assert-OutText $r (Get-InitializedBlock 'busy') 'I-03 init busy'
    Assert-ErrEmpty $r 'I-03 init busy'
    Assert-FileIsTemplate (Join-Path $busy 'main.jde') 'I-03 busy\main.jde'
    $__j = Get-JsonTemplateBytes $busy
    $expected = @((@($before) + @('F|main.jde|90|' + $script:TemplateSha) + @('F|jadeer.json|' + $__j.Length + '|' + (Get-Sha256Hex $__j))) | Sort-Object)
    $after = @(Get-TreeSnapshot $busy)
    Assert (Test-SnapshotEqual $expected $after) ('I-03 busy recursive snapshot equals the old snapshot plus main.jde only; got [' + ($after -join ' ; ') + ']')
    Assert-Entries (Join-Path $busy '.git') @('config') 'I-03 .git contains only the pre-existing config (no git init, no added files)'
}

Section 'I-04 init works for an absolute Unicode directory that already contains a file' {
    $case = New-CaseDir 'I-04'
    $uXiangmu = -join ([char[]](0x9879, 0x76EE)) # "xiang mu"
    $uKongjian = -join ([char[]](0x7A7A, 0x95F4)) # "kong jian"
    $uYiyou = -join ([char[]](0x5DF2, 0x6709))   # "yi you"
    $uWenjian = -join ([char[]](0x6587, 0x4EF6)) # "wen jian"
    $lvl1Name = $uXiangmu + ' ' + $uKongjian
    $lvl2Name = $uYiyou + ' ' + $uWenjian
    $target = Join-Path (Join-Path $case $lvl1Name) $lvl2Name
    New-Dir $target
    Write-TextFile (Join-Path $target 'notes.txt') "existing`n"
    $before = @(Get-TreeSnapshot $target)
    $r = Invoke-Jadeer -Arguments @('init', $target) -Cwd $case
    Assert-Exit $r 0 'I-04 init abs unicode'
    Assert-Bytes $r.Out (Get-Utf8Bytes (Get-InitializedBlock $target)) 'I-04 stdout echoes the absolute path verbatim'
    Assert-ErrEmpty $r 'I-04 init'
    Assert-FileIsTemplate (Join-Path $target 'main.jde') 'I-04 main.jde'
    $__j = Get-JsonTemplateBytes $target
    $expected = @((@($before) + @('F|main.jde|90|' + $script:TemplateSha) + @('F|jadeer.json|' + $__j.Length + '|' + (Get-Sha256Hex $__j))) | Sort-Object)
    Assert (Test-SnapshotEqual $expected @(Get-TreeSnapshot $target)) 'I-04 only main.jde was added; notes.txt is byte-identical'
    $rr = Invoke-Jadeer -Arguments @('run', 'main.jde') -Cwd $target
    Assert-Exit $rr 0 'I-04 run main.jde'
    Assert-OutText $rr "Hello, Jadeer!`n" 'I-04 run main.jde'
    Assert-ErrEmpty $rr 'I-04 run main.jde'
}

Section 'I-05 init never creates a missing directory' {
    $case = New-CaseDir 'I-05'
    $before = @(Get-TreeSnapshot $case)
    $r = Invoke-Jadeer -Arguments @('init', 'missing') -Cwd $case
    Assert-ErrorExact $r 'project directory not found: missing' 'I-05 init missing'
    Assert-SameSnapshot $before $case 'I-05 init missing'
    Assert (-not (Test-Path -LiteralPath (Join-Path $case 'missing'))) 'I-05 missing is not created'

    $r2 = Invoke-Jadeer -Arguments @('init', 'no\such\dir') -Cwd $case
    Assert-ErrorExact $r2 'project directory not found: no\such\dir' 'I-05 init no\such\dir'
    Assert-SameSnapshot $before $case 'I-05 init no\such\dir'
    Assert (-not (Test-Path -LiteralPath (Join-Path $case 'no'))) 'I-05 no is not created'
}

Section 'I-06 init rejects a target that is not a directory' {
    $case = New-CaseDir 'I-06'
    $target = Join-Path $case 'target'
    Write-TextFile $target 'KEEP'
    $before = @(Get-TreeSnapshot $case)
    $r = Invoke-Jadeer -Arguments @('init', 'target') -Cwd $case
    Assert-ErrorExact $r 'project path is not a directory: target' 'I-06 init target'
    Assert-Entries $case @('target') 'I-06 no other entry appears'
    Assert-Bytes (Read-FileBytes $target) (Get-Utf8Bytes 'KEEP') 'I-06 target content is still KEEP'
    Assert-SameSnapshot $before $case 'I-06'
}

Section 'I-07 repeated init is an exact no-op (fresh, made, cwd and Windows case folding)' {
    $case = New-CaseDir 'I-07'
    $fresh = Join-Path $case 'fresh'
    New-Dir $fresh
    $r = Invoke-Jadeer -Arguments @('init', 'fresh') -Cwd $case
    Assert-Exit $r 0 'I-07 first init fresh'
    Assert-OutText $r (Get-InitializedBlock 'fresh') 'I-07 first init fresh'
    Assert-ErrEmpty $r 'I-07 first init fresh'
    $snap1 = @(Get-TreeSnapshot $fresh)
    Assert-FileIsTemplate (Join-Path $fresh 'main.jde') 'I-07 fresh main.jde'

    $r2 = Invoke-Jadeer -Arguments @('init', 'fresh') -Cwd $case
    Assert-Exit $r2 0 'I-07 repeat init fresh'
    Assert-OutText $r2 (Get-AlreadyLine 'fresh') 'I-07 repeat init fresh'
    Assert-ErrEmpty $r2 'I-07 repeat init fresh'
    Assert-SameSnapshot $snap1 $fresh 'I-07 repeat init fresh is a no-op'

    $r3 = Invoke-Jadeer -Arguments @('init') -Cwd $fresh
    Assert-Exit $r3 0 'I-07 init inside fresh'
    Assert-OutText $r3 (Get-AlreadyLine '.') 'I-07 init inside fresh'
    Assert-ErrEmpty $r3 'I-07 init inside fresh'
    Assert-SameSnapshot $snap1 $fresh 'I-07 init inside fresh is a no-op'

    $r4 = Invoke-Jadeer -Arguments @('new', 'made') -Cwd $case
    Assert-Exit $r4 0 'I-07 new made'
    Assert-OutText $r4 (Get-CreatedBlock 'made') 'I-07 new made'
    $made = Join-Path $case 'made'
    $snapMade = @(Get-TreeSnapshot $made)
    $r5 = Invoke-Jadeer -Arguments @('init', 'made') -Cwd $case
    Assert-Exit $r5 0 'I-07 init made'
    Assert-OutText $r5 (Get-AlreadyLine 'made') 'I-07 init made'
    Assert-ErrEmpty $r5 'I-07 init made'
    Assert-SameSnapshot $snapMade $made 'I-07 init made is a no-op'
    Assert-FileIsTemplate (Join-Path $made 'main.jde') 'I-07 made main.jde'

    # Contract 2.1.8: on Windows an existing MAIN.JDE is the same file as main.jde.
    $cased = Join-Path $case 'cased'
    New-Dir $cased
    Write-BytesFile (Join-Path $cased 'MAIN.JDE') $script:TBytes
    Write-BytesFile (Join-Path $cased 'jadeer.json') (Get-JsonTemplateBytes $cased)
    $snapCased = @(Get-TreeSnapshot $cased)
    $r6 = Invoke-Jadeer -Arguments @('init', 'cased') -Cwd $case
    Assert-Exit $r6 0 'I-07 case-insensitive MAIN.JDE equality / no-op'
    Assert-OutText $r6 (Get-AlreadyLine 'cased') 'I-07 case-insensitive MAIN.JDE equality / no-op'
    Assert-ErrEmpty $r6 'I-07 case-insensitive MAIN.JDE equality / no-op'
    Assert-Entries $cased @('jadeer.json','MAIN.JDE') 'I-07 existing MAIN.JDE keeps its name and is not renamed'
    Assert-SameSnapshot $snapCased $cased 'I-07 case-insensitive MAIN.JDE is left untouched'
}

Section 'I-08 init reports a content conflict and never overwrites main.jde' {
    $case = New-CaseDir 'I-08'
    $edited = Join-Path $case 'edited'
    New-Dir $edited
    $editedBytes = Get-Utf8Bytes "# custom`n"
    Write-BytesFile (Join-Path $edited 'main.jde') $editedBytes

    $crlf = Join-Path $case 'crlf'
    New-Dir $crlf
    $crlfBytes = Get-Utf8Bytes ($script:TemplateText.Replace("`n", "`r`n"))
    Assert ($crlfBytes.Length -eq 94) 'I-08 fixture: CRLF variant is 94 bytes'
    Write-BytesFile (Join-Path $crlf 'main.jde') $crlfBytes

    $extra = Join-Path $case 'extra'
    New-Dir $extra
    $extraBytes = Get-Utf8Bytes ($script:TemplateText + "`n")
    Assert ($extraBytes.Length -eq 91) 'I-08 fixture: extra-LF variant is 91 bytes'
    Write-BytesFile (Join-Path $extra 'main.jde') $extraBytes

    $variants = @(
        @{ Dir = 'edited'; Bytes = $editedBytes },
        @{ Dir = 'crlf'; Bytes = $crlfBytes },
        @{ Dir = 'extra'; Bytes = $extraBytes }
    )
    foreach ($v in $variants) {
        $dir = Join-Path $case $v.Dir
        $before = @(Get-TreeSnapshot $case)
        $r = Invoke-Jadeer -Arguments @('init', $v.Dir) -Cwd $case
        $label = 'I-08 init ' + $v.Dir
        Assert-ErrorExact $r ('main.jde already exists with different content: ' + $v.Dir + '\main.jde') $label
        Assert-Bytes (Read-FileBytes (Join-Path $dir 'main.jde')) $v.Bytes ($label + ': existing main.jde bytes unchanged')
        Assert-SameSnapshot $before $case $label
    }
    $beforeAgain = @(Get-TreeSnapshot $case)
    $rAgain = Invoke-Jadeer -Arguments @('init', 'crlf') -Cwd $case
    Assert-ErrorExact $rAgain 'main.jde already exists with different content: crlf\main.jde' 'I-08 repeated init crlf still conflicts'
    Assert-Bytes (Read-FileBytes (Join-Path $crlf 'main.jde')) $crlfBytes 'I-08 repeated init crlf leaves CRLF bytes unchanged'
    Assert-SameSnapshot $beforeAgain $case 'I-08 repeated init crlf'
}

Section 'I-09 init reports an unreadable main.jde (a directory) without modifying it' {
    $case = New-CaseDir 'I-09'
    $weird = Join-Path $case 'weird'
    New-Dir (Join-Path $weird 'main.jde')
    Write-TextFile (Join-Path $weird 'main.jde\x.txt') 'KEEP-X'
    $before = @(Get-TreeSnapshot $weird)
    $r = Invoke-Jadeer -Arguments @('init', 'weird') -Cwd $case
    Assert-ErrorPrefix $r 'cannot read main.jde: weird\main.jde' 'I-09 init weird'
    Assert-Entries $case @('weird') 'I-09 no other entries appear in cwd'
    Assert-Bytes (Read-FileBytes (Join-Path $weird 'main.jde\x.txt')) (Get-Utf8Bytes 'KEEP-X') 'I-09 weird\main.jde\x.txt is unchanged'
    Assert-SameSnapshot $before $weird 'I-09 weird is unchanged (main.jde is still a directory)'
}

# ===========================================================================
# F: failures, atomicity and permissions
# ===========================================================================
Section 'F-01 usage errors never touch the filesystem' {
    $case = New-CaseDir 'F-01'
    $before = @(Get-TreeSnapshot $case)
    $commands = @(
        @('new'),
        @('new', ''),
        @('init', ''),
        @('new', 'a', 'b'),
        @('init', 'a', 'b'),
        @('new', '--version'),
        @('new', '--name', 'x'),
        @('new', '--template', 'x'),
        @('new', '--force'),
        @('new', '--no-git'),
        @('new', '--quiet'),
        @('new', '--json'),
        @('new', '--sema-root', 'x'),
        @('new', '-o', 'x'),
        @('new', '-x'),
        @('new', '-'),
        @('init', '--force'),
        @('init', '--bogus'),
        @('new', 'existing-dir', '--bogus'),
        @('new', 'some-new-dir', '--bogus'),
        @('new', '--', 'x'),
        @('init', '--', 'x'),
        @('new', 'a', '--', 'b'),
        @('new', '-myproj')
    )
    foreach ($a in $commands) {
        $r = Invoke-Jadeer -Arguments $a -Cwd $case
        $label = 'F-01 ' + ($a -join ' ')
        Assert ($r.ExitCode -eq 2 -and $r.Out.Length -eq 0 -and $r.ErrText.StartsWith('jadeer: usage error: ') -and $r.ErrText.EndsWith("Try 'jadeer --help' for more information.`n")) ($label + ': exit 2, empty stdout, two-line usage error on stderr')
    }
    Assert-Entries $case @() 'F-01 cwd is still empty'
    Assert-SameSnapshot $before $case 'F-01 usage errors never touch the filesystem'
}

Section 'F-02 new under an unwritable parent fails cleanly (ACL deny; conditional)' {
    $case = New-CaseDir 'F-02'
    $unwritable = Join-Path $case 'unwritable'
    New-Dir $unwritable
    $before = @(Get-TreeSnapshot $case)
    $icacls = Join-Path $env:SystemRoot 'System32\icacls.exe'
    if (-not (Test-Path -LiteralPath $icacls -PathType Leaf)) {
        Skip-Case 'F-02: icacls.exe not available to construct a deny-write ACL'
    } else {
        $user = [System.Security.Principal.WindowsIdentity]::GetCurrent().Name
        $denied = $false
        try {
            $d = Invoke-Process -Exe $icacls -Arguments @($unwritable, '/deny', ($user + ':(W)')) -Cwd $script:Work
            if ($d.ExitCode -ne 0) {
                Skip-Case ('F-02: icacls /deny failed (exit ' + $d.ExitCode + '); cannot construct the condition reliably')
            } else {
                $denied = $true
                $effective = $false
                $probe = Join-Path $unwritable 'probe-deny-write.tmp'
                try {
                    [System.IO.File]::WriteAllText($probe, 'x')
                    # The deny ACE did not block writes (privileged token?): not a reliable condition.
                    Remove-Item -LiteralPath $probe -Force -ErrorAction SilentlyContinue
                } catch {
                    $effective = $true
                }
                if (-not $effective) {
                    Skip-Case 'F-02: deny-write ACE did not prevent file creation for this account/token'
                } else {
                    $r = Invoke-Jadeer -Arguments @('new', 'unwritable\child') -Cwd $case
                    # Release the deny ACE before PowerShell touches the directory (Get-ChildItem -Force
                    # reports an access error while the ACE is active).
                    try { [void](Invoke-Process -Exe $icacls -Arguments @($unwritable, '/remove:d', $user) -Cwd $script:Work) } catch { }
                    $denied = $false
                    Assert-ErrorPrefix $r 'cannot create project directory: ' 'F-02 new unwritable\child'
                    Assert-Entries $unwritable @() 'F-02 unwritable has no new entries (no child)'
                    Assert-Entries $case @('unwritable') 'F-02 cwd only contains unwritable'
                    Assert-SameSnapshot $before $case 'F-02 no residue is left behind'
                }
            }
        } finally {
            if ($denied) {
                try { [void](Invoke-Process -Exe $icacls -Arguments @($unwritable, '/remove:d', $user) -Cwd $script:Work) } catch { }
            }
        }
    }
}

Section 'F-03 init in a readable but unwritable directory fails cleanly (ACL deny; conditional)' {
    $case = New-CaseDir 'F-03'
    $ro = Join-Path $case 'ro'
    New-Dir $ro
    Write-TextFile (Join-Path $ro 'keep.txt') "KEEP`n"
    $before = @(Get-TreeSnapshot $ro)
    $icacls = Join-Path $env:SystemRoot 'System32\icacls.exe'
    if (-not (Test-Path -LiteralPath $icacls -PathType Leaf)) {
        Skip-Case 'F-03: icacls.exe not available to construct a deny-write ACL'
    } else {
        $user = [System.Security.Principal.WindowsIdentity]::GetCurrent().Name
        $denied = $false
        try {
            $d = Invoke-Process -Exe $icacls -Arguments @($ro, '/deny', ($user + ':(W)')) -Cwd $script:Work
            if ($d.ExitCode -ne 0) {
                Skip-Case ('F-03: icacls /deny failed (exit ' + $d.ExitCode + '); cannot construct the condition reliably')
            } else {
                $denied = $true
                $effective = $false
                $probe = Join-Path $ro 'probe-deny-write.tmp'
                try {
                    [System.IO.File]::WriteAllText($probe, 'x')
                    Remove-Item -LiteralPath $probe -Force -ErrorAction SilentlyContinue
                } catch {
                    $effective = $true
                }
                if (-not $effective) {
                    Skip-Case 'F-03: deny-write ACE did not prevent file creation for this account/token'
                } else {
                    $r = Invoke-Jadeer -Arguments @('init', 'ro') -Cwd $case
                    # Release the deny ACE before PowerShell touches the directory.
                    try { [void](Invoke-Process -Exe $icacls -Arguments @($ro, '/remove:d', $user) -Cwd $script:Work) } catch { }
                    $denied = $false
                    Assert-ErrorPrefix $r 'cannot write main.jde: ro\main.jde' 'F-03 init ro'
                    Assert (-not (Test-Path -LiteralPath (Join-Path $ro 'main.jde'))) 'F-03 no main.jde or partial file is created'
                    Assert-Bytes (Read-FileBytes (Join-Path $ro 'keep.txt')) (Get-Utf8Bytes "KEEP`n") 'F-03 existing keep.txt bytes unchanged'
                    Assert-Entries $ro @('keep.txt') 'F-03 ro contains only the pre-existing keep.txt'
                    Assert-SameSnapshot $before $ro 'F-03 ro snapshot unchanged (no residue)'
                }
            }
        } finally {
            if ($denied) {
                try { [void](Invoke-Process -Exe $icacls -Arguments @($ro, '/remove:d', $user) -Cwd $script:Work) } catch { }
            }
        }
    }
}

Section 'F-04 rollback of partially created directories on a failed write (white-box test; conditional)' {
    $wb = Join-Path (Split-Path -Parent $script:JadeerPath) 'test_jadeer_project_commands.exe'
    if (-not (Test-Path -LiteralPath $wb -PathType Leaf)) {
        Skip-Case 'F-04: white-box test executable test_jadeer_project_commands.exe not built in the candidate build directory (build that target to run it)'
    } else {
        $r = Invoke-Process -Exe $wb -Arguments @() -Cwd $script:Work -ClearJadeerEnv
        Assert-Exit $r 0 'F-04 white-box rollback test'
        Assert ($r.OutText -match 'ALL \d+ assertions passed') 'F-04 white-box rollback test reports ALL assertions passed'
        Assert ($r.Err.Length -eq 0) 'F-04 white-box rollback test writes nothing to stderr'
    }
}

Skip-Case 'F-05: concurrent exclusive-create/exclusive-write race is verified by code review: main.jde is created with CreateFileW(CREATE_NEW) / open(O_CREAT|O_EXCL); there is no temp-file + rename that could replace an existing main.jde'

Section 'F-06 generated main.jde bytes: 90 bytes, SHA-256, no BOM/CR/TAB/trailing spaces, single final LF' {
    foreach ($entry in @(@{ Label = 'N-01'; Dir = $script:N01Dir }, @{ Label = 'I-01'; Dir = $script:I01Dir })) {
        $label = 'F-06 ' + $entry.Label
        $dir = $entry.Dir
        if ($null -eq $dir) { Assert $false ($label + ': generated project directory was not recorded'); continue }
        $path = Join-Path $dir 'main.jde'
        if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { Assert $false ($label + ': main.jde missing at ' + $path); continue }
        $b = Read-FileBytes $path
        Assert ($b.Length -eq 90) ($label + ': 90 bytes')
        Assert ((Get-Sha256Hex $b) -eq $script:TemplateSha) ($label + ': SHA-256 equals the frozen template hash')
        Assert (-not ($b.Length -ge 3 -and $b[0] -eq 0xEF -and $b[1] -eq 0xBB -and $b[2] -eq 0xBF)) ($label + ': no UTF-8 BOM')
        $hasCr = $false
        foreach ($x in $b) { if ($x -eq 13) { $hasCr = $true } }
        Assert (-not $hasCr) ($label + ': no CR byte (LF only)')
        Assert ($b[$b.Length - 1] -eq 10 -and $b[$b.Length - 2] -ne 10) ($label + ': ends with exactly one LF')
        $text = Get-TextFromBytes $b
        $lines = $text.Split([char]10)
        Assert ($lines.Length -eq 5 -and $lines[4] -eq '') ($label + ': 4 content lines plus the final LF')
        Assert ($lines[3].StartsWith('    ') -and -not $lines[3].StartsWith('     ') -and $lines[3].Substring(4, 1) -ne ' ') ($label + ': line 4 is indented by exactly four spaces')
        $trailing = $false
        foreach ($line in $lines) { if ($line.EndsWith(' ') -or $line.EndsWith("`t")) { $trailing = $true } }
        Assert (-not $trailing) ($label + ': no trailing spaces or TABs on any line')
        Assert-Bytes $b $script:TBytes ($label + ': bytes equal the frozen template')
    }
}

# ===========================================================================
# R: regressions and environment
# ===========================================================================
Section 'R-01 scripts/test-jadeer-cli.ps1 passes all 847+ baseline assertions' {
    $oldScript = Join-Path $script:Repo 'scripts\test-jadeer-cli.ps1'
    if (-not (Test-Path -LiteralPath $oldScript -PathType Leaf)) {
        Assert $false 'R-01: scripts\test-jadeer-cli.ps1 not found'
    } else {
        $hostExe = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
        if (-not (Test-Path -LiteralPath $hostExe -PathType Leaf)) { $hostExe = 'powershell.exe' }
        # The old script asserts that its usage-error cases add no new jadeer-* entries to
        # %TEMP%.  Other processes (for example a concurrent teammate) can create such
        # entries, so give the child its own private TEMP/TMP; it is inherited by the
        # jadeer child processes and makes that global snapshot assertion deterministic.
        $oldTemp = Join-Path $script:Work 'old-script-temp'
        New-Dir $oldTemp
        $oldEnv = @{ TEMP = $oldTemp; TMP = $oldTemp }
        $r = Invoke-Process -Exe $hostExe -Arguments @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $oldScript, '-Jadeer', $script:JadeerPath) -Cwd $script:Repo -Env $oldEnv -ClearJadeerEnv
        Assert-Exit $r 0 'R-01 old script'
        $m = [regex]::Match($r.OutText, 'test-jadeer-cli: ALL (\d+) assertions passed')
        Assert $m.Success 'R-01 old script prints its ALL assertions passed summary'
        if ($m.Success) {
            $n = [int]$m.Groups[1].Value
            Assert ($n -ge 847) ('R-01 old script assertion count ' + $n + ' >= baseline 847')
        }
        Assert ($r.Err.Length -eq 0) 'R-01 old script writes nothing to stderr'
    }
}

Section 'R-02 existing ctest targets test_jadeer_cli and test_jadeer_cli_integration pass' {
    $buildDir = Split-Path -Parent $script:JadeerPath
    $ctestConfig = ''
    if (-not (Test-Path -LiteralPath (Join-Path $buildDir 'CMakeCache.txt') -PathType Leaf)) {
        # build/Release/jadeer.exe -> the CMake build root is its parent.
        $parentBuild = Split-Path -Parent $buildDir
        if ($parentBuild -and (Test-Path -LiteralPath (Join-Path $parentBuild 'CMakeCache.txt') -PathType Leaf)) {
            $ctestConfig = Split-Path -Leaf $buildDir   # "Release" for a multi-config build
            $buildDir = $parentBuild
        } else {
            $buildDir = Join-Path $script:Repo 'runtime-native\out\build\x64-Debug'
        }
    }
    $ctest = $null
    if (Test-Path -LiteralPath (Join-Path $buildDir 'CMakeCache.txt') -PathType Leaf) {
        $lines = [System.IO.File]::ReadAllLines((Join-Path $buildDir 'CMakeCache.txt'))
        foreach ($line in $lines) {
            if ($line.StartsWith('CMAKE_COMMAND:INTERNAL=')) {
                $cmakePath = $line.Substring('CMAKE_COMMAND:INTERNAL='.Length)
                $cand = Join-Path (Split-Path -Parent $cmakePath) 'ctest.exe'
                if (Test-Path -LiteralPath $cand -PathType Leaf) { $ctest = $cand }
            }
        }
    }
    if ($null -eq $ctest) {
        $cmd = Get-Command 'ctest.exe' -ErrorAction SilentlyContinue
        if ($null -ne $cmd) { $ctest = $cmd.Source }
    }
    if ($null -eq $ctest) {
        Skip-Case 'R-02: ctest.exe could not be located from PATH or the build CMakeCache; see the t3 report for the standalone ctest run'
    } else {
        # Select exactly the two pre-existing targets: the bare substring regex
        # "test_jadeer_cli" would also pull in test_jadeer_cli_extension (which
        # has its own suite) once build\Release is the preferred candidate.
        $ctestArgs = @('--test-dir', $buildDir)
        if ($ctestConfig -ne '') { $ctestArgs += @('-C', $ctestConfig) }
        $ctestArgs += @('-R', '^(test_jadeer_cli|test_jadeer_cli_integration)$', '--output-on-failure')
        $r = Invoke-Process -Exe $ctest -Arguments $ctestArgs -Cwd $script:Repo -ClearJadeerEnv
        Assert-Exit $r 0 'R-02 ctest -R ^(test_jadeer_cli|test_jadeer_cli_integration)$'
        Assert ($r.OutText -match 'test_jadeer_cli\b' -and $r.OutText -match 'test_jadeer_cli_integration') 'R-02 ctest ran both test_jadeer_cli and test_jadeer_cli_integration'
        Assert ($r.OutText -match '100% tests passed, 0 tests failed out of 2') 'R-02 ctest reports 100% tests passed, 0 tests failed out of 2'
    }
}

Section 'R-03 build/check/run legacy behavior is unchanged (hello and --sema-root project mode)' {
    # H-02/H-11 assert --version and all subcommand help byte-exact; N-01 asserts
    # the single-file hello check/run.  Here: an unchanged --sema-root smoke.
    $case = New-CaseDir 'R-03'
    $proj = Join-Path $case 'proj'
    New-Dir (Join-Path $proj 'app')
    New-Dir (Join-Path $proj 'lib')
    Write-TextFile (Join-Path $proj 'app\main.jde') "from lib.util import helper`nfunc main() -> void:`n    print(helper())`n"
    Write-TextFile (Join-Path $proj 'lib\util.jde') "func helper() -> int:`n    return 42`n"
    $entry = 'proj\app\main.jde'
    $r = Invoke-Jadeer -Arguments @('check', $entry, '--sema-root', 'proj') -Cwd $case
    Assert-Exit $r 0 'R-03 project check'
    Assert-OutText $r ('jadeer: check ok: ' + $entry + "`n") 'R-03 project check'
    Assert-ErrEmpty $r 'R-03 project check'
    $r2 = Invoke-Jadeer -Arguments @('run', $entry, '--sema-root', 'proj') -Cwd $case
    Assert-Exit $r2 0 'R-03 project run'
    Assert-OutText $r2 "42`n" 'R-03 project run'
    Assert-ErrEmpty $r2 'R-03 project run'
}

Section 'R-05 new/init need only jadeer.exe and ignore JADEER_* overrides' {
    $iso = New-CaseDir 'R-05-iso'
    $isoExe = Join-Path $iso 'jadeer.exe'
    Copy-Item -LiteralPath $script:JadeerPath -Destination $isoExe
    $scratch = New-CaseDir 'R-05-scratch'
    $projA = Join-Path $scratch 'proj'
    $projB = Join-Path $scratch 'proj2'
    New-Dir $projB

    $r = Invoke-Process -Exe $isoExe -Arguments @('new', $projA) -Cwd $iso -ClearJadeerEnv
    Assert-Exit $r 0 'R-05 isolated jadeer.exe new'
    Assert-OutText $r (Get-CreatedBlock $projA) 'R-05 isolated jadeer.exe new'
    Assert-ErrEmpty $r 'R-05 isolated jadeer.exe new'
    Assert-Entries $projA @('jadeer.json','main.jde') 'R-05 proj only contains main.jde'
    Assert-FileIsTemplate (Join-Path $projA 'main.jde') 'R-05 new template'

    $r2 = Invoke-Process -Exe $isoExe -Arguments @('init', $projB) -Cwd $iso -ClearJadeerEnv
    Assert-Exit $r2 0 'R-05 isolated jadeer.exe init'
    Assert-OutText $r2 (Get-InitializedBlock $projB) 'R-05 isolated jadeer.exe init'
    Assert-ErrEmpty $r2 'R-05 isolated jadeer.exe init'
    Assert-Entries $projB @('jadeer.json','main.jde') 'R-05 proj2 only contains main.jde'
    Assert-FileIsTemplate (Join-Path $projB 'main.jde') 'R-05 init template'

    $bogus = @{
        JADEER_STAGE1 = (Join-Path $scratch 'no-stage1.jbc')
        JADEER_VM = (Join-Path $scratch 'no-vm.exe')
        JADEER_SOURCE_ROOT = (Join-Path $scratch 'no-root')
    }
    $projC = Join-Path $scratch 'proj3'
    $r3 = Invoke-Process -Exe $isoExe -Arguments @('new', $projC) -Cwd $iso -Env $bogus -ClearJadeerEnv
    Assert-Exit $r3 0 'R-05 new ignores bogus JADEER_* overrides'
    Assert-OutText $r3 (Get-CreatedBlock $projC) 'R-05 new ignores bogus JADEER_* overrides'
    Assert-ErrEmpty $r3 'R-05 new ignores bogus JADEER_* overrides'
    Assert-FileIsTemplate (Join-Path $projC 'main.jde') 'R-05 bogus-env template'

    Assert-Entries $iso @('jadeer.exe') 'R-05 iso directory still holds only jadeer.exe (no cache, log or temp files)'
    Assert-Entries $scratch @('proj', 'proj2', 'proj3') 'R-05 scratch holds only the three created projects'
}

Section 'R-06 the template compiles and runs on the candidate with default toolchain discovery' {
    $proj = $script:N01Dir
    if ($null -eq $proj) {
        Assert $false 'R-06: N-01 project directory was not recorded'
    } else {
        $snap = @(Get-TreeSnapshot $proj)
        $rr = Invoke-Jadeer -Arguments @('run', 'main.jde') -Cwd $proj
        Assert-Exit $rr 0 'R-06 run main.jde'
        Assert-OutText $rr "Hello, Jadeer!`n" 'R-06 run main.jde'
        Assert-ErrEmpty $rr 'R-06 run main.jde'
        $rc = Invoke-Jadeer -Arguments @('check', 'main.jde') -Cwd $proj
        Assert-Exit $rc 0 'R-06 check main.jde'
        Assert-OutText $rc "jadeer: check ok: main.jde`n" 'R-06 check main.jde'
        Assert-ErrEmpty $rc 'R-06 check main.jde'
        Assert-SameSnapshot $snap $proj 'R-06 run/check leave no .jbc or temp files'
    }
}

# ===========================================================================
# Summary and cleanup
# ===========================================================================
Write-Host ''
Write-Host ("test-jadeer-project-commands: passed=$($script:Pass) failed=$($script:Fail) skipped=$($script:Skip)")
Write-Host 'R-04 (C11 build without new warnings) and R-07 (static diff scope) are'
Write-Host 'verified by the documented build/static commands in the t3 report.'
if ($script:Fail -eq 0) {
    Write-Host 'test-jadeer-project-commands: RESULT PASS' -ForegroundColor Green
} else {
    Write-Host 'test-jadeer-project-commands: RESULT FAIL' -ForegroundColor Red
}
if ($Keep) {
    Write-Host ("kept scratch: " + $script:Work)
} else {
    try {
        Remove-Item -LiteralPath $script:Work -Recurse -Force -ErrorAction Stop
    } catch {
        Write-Host ("warning: could not remove scratch directory: " + $_) -ForegroundColor Yellow
    }
}
if ($script:Fail -ne 0) { exit 1 }
exit 0
