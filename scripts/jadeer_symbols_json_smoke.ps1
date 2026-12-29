<#
.SYNOPSIS
    Smoke / acceptance checks for the Jadeer structured symbols export
    (`jadeer symbols`, JSON symbol export contract (jadeer-docs) v1.0).

.DESCRIPTION
    Drives the real unified `jadeer` CLI (build/Release/jadeer.exe by default)
    against the read-only acceptance fixtures under compiler/fixtures/ and checks:

      * project-mode export of the 23-symbol / 24-edge fixture (files, modules,
        module docs, imports, every symbol field, every edge field and order);
      * single-file mode (compiler/fixtures/diagnostics_json/hello.jde) and the
        zero-symbol empty fixture;
      * deterministic bytes (repeat run, --stdout vs -o, different cwd);
      * compact UTF-8 (no BOM, single line + trailing LF, raw non-ASCII);
      * the failure matrix: exit codes 2 / 3 / 4, stdout always empty, stderr
        non-empty, -o target untouched, no temporary leftovers;
      * top-level help lists `symbols`; `jadeer symbols --help` exits 0;
      * `jadeer check` / `check --json` still work on the same fixtures;
      * optional real-library coverage (S:\jadeer-libs\state-manager and
        blackboard) when those read-only libraries exist on the machine.

    The script only uses the PowerShell standard library and writes scratch
    files under %TEMP% (or -WorkRoot). It never modifies the repository.

.PARAMETER Jadeer
    Path to jadeer.exe. Default: <repo>\build\Release\jadeer.exe.

.PARAMETER Vm
    Optional JADEER_VM override for every invocation.

.PARAMETER Stage1
    Optional JADEER_STAGE1 override (a freshly rebuilt stage1.jbc) for every
    invocation.

.PARAMETER WorkRoot
    Scratch directory. Default: a fresh %TEMP%\jadeer-symbols-smoke-<guid>.

.PARAMETER Keep
    Keep the scratch directory for inspection.

.PARAMETER SkipRealLibs
    Skip the optional S:\jadeer-libs real-library checks.

.EXAMPLE
    powershell -NoProfile -ExecutionPolicy Bypass -File scripts\jadeer_symbols_json_smoke.ps1
#>
param(
    [string]$Jadeer = '',
    [string]$Vm = '',
    [string]$Stage1 = '',
    [string]$WorkRoot = '',
    [switch]$Keep,
    [switch]$SkipRealLibs
)

$ErrorActionPreference = 'Stop'

$script:Repo = Split-Path -Parent $PSScriptRoot
$script:Checks = 0
$script:Failures = 0
$script:EmDash = [string][char]0x2014

if (-not $Jadeer) {
    $Jadeer = Join-Path $script:Repo 'build\Release\jadeer.exe'
}
if (-not (Test-Path -LiteralPath $Jadeer -PathType Leaf)) {
    Write-Host "jadeer-symbols-smoke: jadeer.exe not found: $Jadeer" -ForegroundColor Red
    Write-Host "Build it first: cmake --build build --config Release --target jadeer"
    exit 2
}
$script:JadeerPath = (Resolve-Path -LiteralPath $Jadeer).Path

$script:DefaultEnv = @{}
if ($Stage1) {
    if (-not (Test-Path -LiteralPath $Stage1 -PathType Leaf)) {
        Write-Host "jadeer-symbols-smoke: -Stage1 not found: $Stage1" -ForegroundColor Red
        exit 2
    }
    $script:DefaultEnv['JADEER_STAGE1'] = (Resolve-Path -LiteralPath $Stage1).Path
}
if ($Vm) {
    if (-not (Test-Path -LiteralPath $Vm -PathType Leaf)) {
        Write-Host "jadeer-symbols-smoke: -Vm not found: $Vm" -ForegroundColor Red
        exit 2
    }
    $script:DefaultEnv['JADEER_VM'] = (Resolve-Path -LiteralPath $Vm).Path
}

$script:CreatedWorkRoot = $false
if (-not $WorkRoot) {
    $WorkRoot = Join-Path $env:TEMP ('jadeer-symbols-smoke-' + [Guid]::NewGuid().ToString('N'))
    $script:CreatedWorkRoot = $true
}
if (-not (Test-Path -LiteralPath $WorkRoot -PathType Container)) {
    New-Item -ItemType Directory -Force -Path $WorkRoot | Out-Null
}
$script:Work = (Resolve-Path -LiteralPath $WorkRoot).Path

# ---------------------------------------------------------------------------
# Assertion / output helpers
# ---------------------------------------------------------------------------

function Add-Pass([string]$Message) {
    $script:Checks++
    Write-Host "[PASS] $Message"
}

function Add-Fail([string]$Message) {
    $script:Checks++
    $script:Failures++
    Write-Host "[FAIL] $Message" -ForegroundColor Red
}

function Check([bool]$Condition, [string]$Message) {
    if ($Condition) { Add-Pass $Message } else { Add-Fail $Message }
}

function Test-SameValue($Actual, $Expected) {
    if ($null -eq $Expected) { return ($null -eq $Actual) }
    if ($null -eq $Actual) { return $false }
    return ([string]$Actual -ceq [string]$Expected)
}

function Show-Value($v) {
    if ($null -eq $v) { return '<null>' }
    return [string]$v
}

# ---------------------------------------------------------------------------
# Process invocation with raw stdout bytes (Windows PowerShell 5.1 compatible)
# ---------------------------------------------------------------------------

function ConvertTo-ArgText([string]$Arg) {
    if ($Arg.Length -eq 0) { return '""' }
    if ($Arg -notmatch '[\s"]') { return $Arg }
    $b = $Arg -replace '(\\*)"', '$1$1\"'
    $b = $b -replace '(\\+)$', '$1$1'
    return '"' + $b + '"'
}

function Invoke-Jadeer {
    param(
        [string[]]$Arguments,
        [string]$Cwd = $script:Repo,
        [hashtable]$Environment = $null
    )
    if ($null -eq $Environment) { $Environment = $script:DefaultEnv }
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $script:JadeerPath
    $parts = @()
    foreach ($a in $Arguments) { $parts += (ConvertTo-ArgText $a) }
    $psi.Arguments = ($parts -join ' ')
    $psi.WorkingDirectory = $Cwd
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.CreateNoWindow = $true
    foreach ($k in $Environment.Keys) {
        $psi.EnvironmentVariables[$k] = [string]$Environment[$k]
    }
    $p = New-Object System.Diagnostics.Process
    $p.StartInfo = $psi
    [void]$p.Start()
    $ms = New-Object System.IO.MemoryStream
    $outTask = $p.StandardOutput.BaseStream.CopyToAsync($ms)
    $errTask = $p.StandardError.ReadToEndAsync()
    $p.WaitForExit()
    $outTask.Wait()
    $outBytes = $ms.ToArray()
    $errText = $errTask.Result
    $exitCode = $p.ExitCode
    $p.Dispose()
    $ms.Dispose()
    return [pscustomobject]@{
        ExitCode = $exitCode
        OutBytes = $outBytes
        OutText = [System.Text.Encoding]::UTF8.GetString($outBytes)
        Err = $errText
    }
}

# ---------------------------------------------------------------------------
# Fixture data
# ---------------------------------------------------------------------------

$fixtureRoot = Join-Path $script:Repo 'compiler\fixtures\json_symbol_export'
$fixtureMain = Join-Path $fixtureRoot 'main.jde'
$fixtureEmpty = Join-Path $script:Repo 'compiler\fixtures\json_symbol_export_empty\empty.jde'
$hello = Join-Path $script:Repo 'compiler\fixtures\diagnostics_json\hello.jde'
$semaUndefined = Join-Path $script:Repo 'compiler\fixtures\diagnostics_json\sema_undefined.jde'
$parseBroken = Join-Path $script:Repo 'compiler\fixtures\diagnostics_json\parse_expected_token.jde'

$script:FixtureText = @{}
$script:FixtureText['main'] = [System.IO.File]::ReadAllText((Join-Path $fixtureRoot 'main.jde'), [System.Text.Encoding]::UTF8)
$script:FixtureText['src.board'] = [System.IO.File]::ReadAllText((Join-Path $fixtureRoot 'src\board.jde'), [System.Text.Encoding]::UTF8)
$script:FixtureText['src.state_like'] = [System.IO.File]::ReadAllText((Join-Path $fixtureRoot 'src\state_like.jde'), [System.Text.Encoding]::UTF8)

# 1-based (line, scalar column) -> UTF-8 byte offset for the ASCII acceptance fixtures.
function Get-FixtureOffset([string]$ModuleName, [int]$Line, [int]$Column) {
    $text = $script:FixtureText[$ModuleName]
    $lines = $text -split "`n", -1
    $offset = 0
    for ($i = 0; $i -lt ($Line - 1); $i++) {
        $offset += [System.Text.Encoding]::UTF8.GetByteCount($lines[$i]) + 1
    }
    $prefix = ''
    if ($Column -gt 1) { $prefix = $lines[$Line - 1].Substring(0, $Column - 1) }
    return $offset + [System.Text.Encoding]::UTF8.GetByteCount($prefix)
}

function Sym-Row($q, $kind, $container, $sig, $type, $sl, $sc, $el, $ec, $so, $eo, $doc) {
    return @{ Q = $q; Kind = $kind; Container = $container; Sig = $sig; Type = $type;
              SL = $sl; SC = $sc; EL = $el; EC = $ec; SO = $so; EO = $eo; Doc = $doc }
}

# JSON symbol export contract (jadeer-docs) section 9.2 / 9.3 (all 23 symbols).
$script:ExpectedSymbols = @(
    (Sym-Row 'main::describe' 'function' $null 'func describe(p: Priority) -> String' 'String' 7 1 13 1 224 394 'Render a human readable priority label.'),
    (Sym-Row 'main::main' 'function' $null 'func main() -> void' 'void' 13 1 23 1 394 694 'Create a board, mutate it and drive it through the interface.'),
    (Sym-Row 'src.board::Board' 'class' $null 'class Board' $null 24 1 47 1 595 1227 'A simple in-memory board.'),
    (Sym-Row 'src.board::Board._init' 'method' 'src.board::Board' 'func _init() -> void' 'void' 31 5 35 5 751 856 $null),
    (Sym-Row 'src.board::Board._values' 'field' 'src.board::Board' 'var _values: Dictionary[String, int]' 'Dictionary[String, int]' 29 5 29 46 704 745 $null),
    (Sym-Row 'src.board::Board.get_int' 'method' 'src.board::Board' 'func get_int(key: String) -> int' 'int' 35 5 41 5 856 1043 'Read an int slot, falling back to DEFAULT_HP.'),
    (Sym-Row 'src.board::Board.revision' 'field' 'src.board::Board' 'var revision: int' 'int' 28 5 28 26 678 699 'Number of writes applied so far.'),
    (Sym-Row 'src.board::Board.set_int' 'method' 'src.board::Board' 'func set_int(key: String, value: int) -> bool' 'bool' 41 5 47 1 1043 1227 'Write a slot and bump the revision counter.'),
    (Sym-Row 'src.board::BoardLike' 'interface' $null 'interface BoardLike' $null 17 1 24 1 420 595 'Shared knowledge board contract.'),
    (Sym-Row 'src.board::BoardLike.get_int' 'method' 'src.board::BoardLike' 'func get_int(key: String) -> int' 'int' 19 5 19 37 470 502 'Read an int slot.'),
    (Sym-Row 'src.board::BoardLike.revision' 'property' 'src.board::BoardLike' 'var revision: int' 'int' 21 5 21 22 547 564 'Number of writes applied so far.'),
    (Sym-Row 'src.board::DEFAULT_HP' 'const' $null 'const DEFAULT_HP: int' 'int' 8 1 8 28 203 230 'Default health value used by get_int.'),
    (Sym-Row 'src.board::FastBoard' 'class' $null 'class FastBoard' $null 47 1 59 1 1227 1497 'A board that can also be driven as a state machine.'),
    (Sym-Row 'src.board::FastBoard._state' 'field' 'src.board::FastBoard' 'var _state: String' 'String' 51 5 51 28 1299 1322 $null),
    (Sym-Row 'src.board::FastBoard.send' 'method' 'src.board::FastBoard' 'func send(event_name: String) -> bool' 'bool' 57 5 59 1 1426 1497 $null),
    (Sym-Row 'src.board::FastBoard.start' 'method' 'src.board::FastBoard' 'func start(state_name: String) -> bool' 'bool' 53 5 57 5 1328 1426 $null),
    (Sym-Row 'src.board::Priority' 'enum' $null 'enum Priority' $null 14 1 14 36 347 382 'Priority of a queued task.'),
    (Sym-Row 'src.board::Priority.High' 'enumMember' 'src.board::Priority' 'High' $null 14 26 14 34 372 380 $null),
    (Sym-Row 'src.board::Priority.Low' 'enumMember' 'src.board::Priority' 'Low' $null 14 17 14 24 363 370 $null),
    (Sym-Row 'src.board::board_count' 'variable' $null 'var board_count: int' 'int' 11 1 11 25 291 315 'Total number of boards created (module-level variable).'),
    (Sym-Row 'src.state_like::StateMachineLike' 'interface' $null 'interface StateMachineLike' $null 6 1 11 1 140 338 'Common contract for drivers used by FastBoard.'),
    (Sym-Row 'src.state_like::StateMachineLike.send' 'method' 'src.state_like::StateMachineLike' 'func send(event_name: String) -> bool' 'bool' 10 5 10 42 300 337 'Deliver an event to the machine.'),
    (Sym-Row 'src.state_like::StateMachineLike.start' 'method' 'src.state_like::StateMachineLike' 'func start(state_name: String) -> bool' 'bool' 8 5 8 43 217 255 'Start the machine in the given state.')
)

function Edge-Row($kind, $source, $target, $sl, $sc, $el, $ec) {
    return @{ Kind = $kind; Source = $source; Target = $target; SL = $sl; SC = $sc; EL = $el; EC = $ec }
}

# JSON symbol export contract (jadeer-docs) section 9.5, in the required sorted order
# (kind, source, target, startOffset, endOffset).
$script:ExpectedEdges = @(
    (Edge-Row 'calls' 'main::main' 'main::describe' 22 11 22 34),
    (Edge-Row 'calls' 'main::main' 'src.board::Board' 14 20 14 31),
    (Edge-Row 'calls' 'main::main' 'src.board::Board.get_int' 15 11 15 26),
    (Edge-Row 'calls' 'main::main' 'src.board::Board.get_int' 18 11 18 27),
    (Edge-Row 'calls' 'main::main' 'src.board::Board.set_int' 16 5 16 32),
    (Edge-Row 'calls' 'main::main' 'src.board::FastBoard' 17 25 17 40),
    (Edge-Row 'calls' 'main::main' 'src.state_like::StateMachineLike.send' 21 11 21 25),
    (Edge-Row 'calls' 'main::main' 'src.state_like::StateMachineLike.start' 20 11 20 26),
    (Edge-Row 'extends' 'src.board::FastBoard' 'src.board::Board' 48 13 48 18),
    (Edge-Row 'implements' 'src.board::Board' 'src.board::BoardLike' 25 16 25 25),
    (Edge-Row 'implements' 'src.board::FastBoard' 'src.state_like::StateMachineLike' 49 16 49 32),
    (Edge-Row 'imports' 'main' 'src.board' 3 1 3 61),
    (Edge-Row 'imports' 'main' 'src.state_like' 4 1 4 44),
    (Edge-Row 'imports' 'src.board' 'src.state_like' 5 1 5 44),
    (Edge-Row 'references' 'main::describe' 'src.board::Priority.High' 8 13 8 26),
    (Edge-Row 'references' 'main::main' 'src.board::DEFAULT_HP' 16 21 16 31),
    (Edge-Row 'references' 'main::main' 'src.board::Priority.High' 22 20 22 33),
    (Edge-Row 'references' 'src.board::Board._init' 'src.board::board_count' 32 9 32 20),
    (Edge-Row 'references' 'src.board::Board.get_int' 'src.board::Board._values' 36 12 36 24),
    (Edge-Row 'references' 'src.board::Board.get_int' 'src.board::Board._values' 37 20 37 32),
    (Edge-Row 'references' 'src.board::Board.get_int' 'src.board::DEFAULT_HP' 38 16 38 26),
    (Edge-Row 'references' 'src.board::Board.set_int' 'src.board::Board._values' 42 9 42 21),
    (Edge-Row 'references' 'src.board::Board.set_int' 'src.board::Board.revision' 43 9 43 22),
    (Edge-Row 'references' 'src.board::FastBoard.start' 'src.board::FastBoard._state' 54 9 54 20)
)

function Set-Sentinel([string]$Path) {
    [System.IO.File]::WriteAllText($Path, 'KEEP-ME', [System.Text.Encoding]::ASCII)
}

function Test-Sentinel([string]$Path) {
    return ((Test-Path -LiteralPath $Path -PathType Leaf) -and ([System.IO.File]::ReadAllText($Path) -eq 'KEEP-ME'))
}

function Check-Failure {
    param(
        [string[]]$Arguments,
        [int]$ExpectedExit,
        [string]$Label,
        [string]$Sentinel = '',
        [string]$Cwd = $script:Repo
    )
    if ($Sentinel -ne '') { Set-Sentinel $Sentinel }
    $r = Invoke-Jadeer -Arguments $Arguments -Cwd $Cwd
    $sentOk = $true
    if ($Sentinel -ne '') { $sentOk = Test-Sentinel $Sentinel }
    $ok = ($r.ExitCode -eq $ExpectedExit) -and ($r.OutBytes.Length -eq 0) -and ($r.Err.Trim().Length -gt 0) -and $sentOk
    if ($ok) {
        Add-Pass ("{0} -> exit={1}, stdout=0 bytes, stderr non-empty{2}" -f $Label, $r.ExitCode, $(if ($Sentinel -ne '') { ', -o target untouched' } else { '' }))
    } else {
        Add-Fail ("{0} -> expected exit {1}, got {2}; stdout bytes={3}; stderr bytes={4}; sentinel intact={5}; stderr: {6}" -f $Label, $ExpectedExit, $r.ExitCode, $r.OutBytes.Length, $r.Err.Length, $sentOk, $r.Err.Trim())
    }
    return $r
}

# ===========================================================================
# 1. Help / version / existing commands
# ===========================================================================
Write-Host ''
Write-Host '--- 1. help, version and compatibility sanity ---'

$r = Invoke-Jadeer -Arguments @('--help')
Check ($r.ExitCode -eq 0 -and $r.Err.Length -eq 0) ('jadeer --help exit=0, stderr empty (exit=' + $r.ExitCode + ')')
Check ($r.OutText -match 'jadeer symbols \[<entry\.jde>\] \[--sema-root <dir>\] \(-o <out\.json> \| --stdout\)') 'top-level help lists the symbols usage line'
Check ($r.OutText -match '(?m)^\s+symbols\s+Export structured symbols JSON') 'top-level help lists the symbols command'

$r = Invoke-Jadeer -Arguments @('symbols', '--help')
Check ($r.ExitCode -eq 0 -and $r.Err.Length -eq 0) ('jadeer symbols --help exit=0, stderr empty (exit=' + $r.ExitCode + ')')
Check ($r.OutText -match 'Usage: jadeer symbols \[<entry\.jde>\]') 'symbols help shows the public usage line'
Check ($r.OutText -match '-o <out\.json>' -and $r.OutText -match '--stdout' -and $r.OutText -match '--sema-root') 'symbols help documents -o, --stdout and --sema-root'

$r = Invoke-Jadeer -Arguments @('--version')
Check ($r.ExitCode -eq 0 -and $r.OutText -ceq "jadeer 1.0.0`nVM 0.3.0`n") ('jadeer --version unchanged (exit=' + $r.ExitCode + ')')

$r = Invoke-Jadeer -Arguments @('check', $hello)
Check ($r.ExitCode -eq 0 -and $r.OutText -match 'jadeer: check ok:') ('existing jadeer check hello.jde still exit=0 (exit=' + $r.ExitCode + ')')

$r = Invoke-Jadeer -Arguments @('check', $hello, '--json')
$jsonOk = $false
if ($r.ExitCode -eq 0 -and $r.OutText.Length -gt 0) {
    try {
        $jdoc = $r.OutText | ConvertFrom-Json
        $jsonOk = ($jdoc.schemaVersion -eq 1) -and ($jdoc.ok -eq $true) -and ($null -eq $jdoc.PSObject.Properties['format'])
    } catch { $jsonOk = $false }
}
Check $jsonOk ('existing check --json still emits the diagnostics document (exit=' + $r.ExitCode + ', stdout bytes=' + $r.OutBytes.Length + ')')

# ===========================================================================
# 2. Project mode export to file
# ===========================================================================
Write-Host ''
Write-Host '--- 2. project-mode export (23 symbols / 24 edges) ---'

$proj1 = Join-Path $script:Work 'proj1.json'
$proj2 = Join-Path $script:Work 'proj2.json'
$proj3 = Join-Path $script:Work 'proj3.json'

$r = Invoke-Jadeer -Arguments @('symbols', $fixtureMain, '--sema-root', $fixtureRoot, '-o', $proj1)
Check ($r.ExitCode -eq 0) ('symbols project -> -o exit=0 (exit=' + $r.ExitCode + ')')
Check ($r.OutBytes.Length -eq 0) ('symbols project -> -o stdout is empty (' + $r.OutBytes.Length + ' bytes)')
Check ($r.Err.Length -eq 0) ('symbols project -> -o stderr is empty (' + $r.Err.Length + ' bytes)')
Check (Test-Path -LiteralPath $proj1 -PathType Leaf) 'project symbols document was published'

$bytes = [System.IO.File]::ReadAllBytes($proj1)
$raw = [System.Text.Encoding]::UTF8.GetString($bytes)

# Encoding: UTF-8 without BOM, compact single line, one trailing LF.
$strictUtf8 = New-Object System.Text.UTF8Encoding($false, $true)
$utf8Ok = $true
try { [void]$strictUtf8.GetString($bytes) } catch { $utf8Ok = $false }
Check $utf8Ok ('project JSON is valid UTF-8 (' + $bytes.Length + ' bytes)')
Check (($bytes.Length -ge 3) -and -not ($bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF)) 'project JSON has no UTF-8 BOM'
$lfCount = 0
$crCount = 0
foreach ($b in $bytes) { if ($b -eq 10) { $lfCount++ }; if ($b -eq 13) { $crCount++ } }
Check (($lfCount -eq 1) -and ($bytes[$bytes.Length - 1] -eq 10)) ('project JSON is one compact line with a trailing LF (LF count=' + $lfCount + ')')
Check ($crCount -eq 0) 'project JSON contains no CR bytes'
$rawNoLf = $raw.Substring(0, $raw.Length - 1)
Check ($rawNoLf -ceq $rawNoLf.Trim()) 'project JSON is compact: no whitespace padding besides the final LF'

# Top-level structure and fixed key order.
$doc = $raw | ConvertFrom-Json
$topNames = @($doc.PSObject.Properties | ForEach-Object { $_.Name }) -join ','
Check ($topNames -ceq 'schemaVersion,format,mode,entry,files,modules,symbols,edges') ('top-level keys are exactly the 8 contract keys in order (' + $topNames + ')')
Check ($raw.StartsWith('{"schemaVersion":1,"format":"jadeer-symbols","mode":"project","entry":"main","files":[')) 'top-level raw key order/prefix matches the contract'
Check ($doc.schemaVersion -eq 1) ('schemaVersion = ' + $doc.schemaVersion)
Check ($doc.format -ceq 'jadeer-symbols') ('format = ' + $doc.format)
Check ($doc.mode -ceq 'project') ('mode = ' + $doc.mode)
Check ($doc.entry -ceq 'main') ('entry = ' + $doc.entry)
Check (@($doc.files).Count -eq 3) ('files.Count = ' + @($doc.files).Count)
Check (@($doc.modules).Count -eq 3) ('modules.Count = ' + @($doc.modules).Count)
Check (@($doc.symbols).Count -eq 23) ('symbols.Count = ' + @($doc.symbols).Count)
Check (@($doc.edges).Count -eq 24) ('edges.Count = ' + @($doc.edges).Count)

# files
$fileRows = @($doc.files | ForEach-Object { $_.path + '->' + $_.module }) -join ','
Check ($fileRows -ceq 'main.jde->main,src/board.jde->src.board,src/state_like.jde->src.state_like') ('files (sorted by path): ' + $fileRows)
$fileKeyOk = (@($doc.files | Where-Object { (@($_.PSObject.Properties | ForEach-Object { $_.Name }) -join ',') -ne 'path,module' }).Count -eq 0)
Check $fileKeyOk 'each files[] object has only path,module in order'
Check ($raw.Contains('{"path":"main.jde","module":"main"}')) 'files[] raw key order path,module'

# modules / docs / imports
$modRows = @($doc.modules | ForEach-Object { $_.name + '->' + $_.file }) -join ','
Check ($modRows -ceq 'main->main.jde,src.board->src/board.jde,src.state_like->src/state_like.jde') ('modules (sorted by name): ' + $modRows)

$expMainDoc = 'main.jde ' + $script:EmDash + ' entry point of the JSON symbol export acceptance fixture.'
$expBoardDoc = 'src/board.jde ' + $script:EmDash + ' typed shared knowledge store (acceptance fixture).' + "`n`n" + 'Module-level documentation paragraph.'
$expStateDoc = 'src/state_like.jde ' + $script:EmDash + ' common contract for board drivers.' + "`n`n" + 'Module docs end here.'
$mMain = @($doc.modules | Where-Object { $_.name -eq 'main' })[0]
$mBoard = @($doc.modules | Where-Object { $_.name -eq 'src.board' })[0]
$mState = @($doc.modules | Where-Object { $_.name -eq 'src.state_like' })[0]
Check ($mMain.doc -ceq $expMainDoc) 'modules[main].doc matches contract section 9.1'
Check ($mBoard.doc -ceq $expBoardDoc) 'modules[src.board].doc matches contract section 9.1'
Check ($mState.doc -ceq $expStateDoc) 'modules[src.state_like].doc matches contract section 9.1'

$modKeyOk = (@($doc.modules | Where-Object { (@($_.PSObject.Properties | ForEach-Object { $_.Name }) -join ',') -ne 'name,file,doc,imports' }).Count -eq 0)
Check $modKeyOk 'each modules[] object has only name,file,doc,imports in order'
Check ($raw.Contains('{"name":"main","file":"main.jde","doc":"main.jde ' + $script:EmDash + ' entry point of the JSON symbol export acceptance fixture.","imports":[')) 'modules[] raw key order name,file,doc,imports'
Check ($raw.Contains($script:EmDash) -and -not $raw.Contains('\u2014')) 'non-ASCII characters are emitted raw UTF-8 (em dash present, no \u2014 escape)'

Check (@($mMain.imports).Count -eq 2) ('modules[main].imports.Count = ' + @($mMain.imports).Count)
Check (@($mBoard.imports).Count -eq 1) ('modules[src.board].imports.Count = ' + @($mBoard.imports).Count)
Check (@($mState.imports).Count -eq 0) ('modules[src.state_like].imports.Count = ' + @($mState.imports).Count)

$imp1 = $raw.IndexOf('{"kind":"from","target":"src.board","external":false,"level":0,"alias":null,"wildcard":false,"names":[{"name":"Board","alias":null},{"name":"FastBoard","alias":null},{"name":"Priority","alias":null},{"name":"DEFAULT_HP","alias":null}],"span":{"startLine":3,"startColumn":1,"endLine":3,"endColumn":61,"startOffset":75,"endOffset":135}}')
$imp2 = $raw.IndexOf('{"kind":"from","target":"src.state_like","external":false,"level":0,"alias":null,"wildcard":false,"names":[{"name":"StateMachineLike","alias":null}],"span":{"startLine":4,"startColumn":1,"endLine":4,"endColumn":44,"startOffset":136,"endOffset":179}}')
$imp3 = $raw.IndexOf('{"kind":"from","target":"src.state_like","external":false,"level":0,"alias":null,"wildcard":false,"names":[{"name":"StateMachineLike","alias":null}],"span":{"startLine":5,"startColumn":1,"endLine":5,"endColumn":44,"startOffset":117,"endOffset":160}}')
Check ($imp1 -ge 0) 'main imports[0] matches contract section 9.4 raw fragment (key order + span)'
Check ($imp2 -ge 0) 'main imports[1] matches contract section 9.4 raw fragment'
Check ($imp3 -ge 0) 'src.board imports[0] matches contract section 9.4 raw fragment'

# symbols: find each expected qualifiedName, check every field.
$symByName = @{}
foreach ($s in @($doc.symbols)) { $symByName[[string]$s.qualifiedName] = $s }
$expectedQNames = @($script:ExpectedSymbols | ForEach-Object { $_.Q })
$actualQNames = @($doc.symbols | ForEach-Object { [string]$_.qualifiedName })
Check (($actualQNames -join "`n") -ceq ($expectedQNames -join "`n")) 'symbols are sorted by qualifiedName and exactly match the 23 expected names'

foreach ($x in $script:ExpectedSymbols) {
    if (-not $symByName.ContainsKey([string]$x.Q)) { Add-Fail ('symbol missing: ' + $x.Q); continue }
    $s = $symByName[[string]$x.Q]
    $parts = [string]$x.Q -split '::', 2
    $expModule = $parts[0]
    $expName = $parts[1]
    if ($expName.Contains('.')) { $expName = $expName.Substring($expName.LastIndexOf('.') + 1) }
    $problems = @()
    $objKeys = @($s.PSObject.Properties | ForEach-Object { $_.Name }) -join ','
    if ($objKeys -cne 'name,qualifiedName,kind,module,container,span,doc,signature,type') { $problems += ('object key order=' + $objKeys) }
    if (-not (Test-SameValue $s.name $expName)) { $problems += ('name=<' + (Show-Value $s.name) + '> expected <' + $expName + '>') }
    if (-not (Test-SameValue $s.module $expModule)) { $problems += ('module=<' + (Show-Value $s.module) + '> expected <' + $expModule + '>') }
    if (-not (Test-SameValue $s.kind $x.Kind)) { $problems += ('kind=<' + (Show-Value $s.kind) + '> expected <' + $x.Kind + '>') }
    if (-not (Test-SameValue $s.container $x.Container)) { $problems += ('container=<' + (Show-Value $s.container) + '> expected <' + (Show-Value $x.Container) + '>') }
    if (-not (Test-SameValue $s.signature $x.Sig)) { $problems += ('signature=<' + (Show-Value $s.signature) + '> expected <' + $x.Sig + '>') }
    if (-not (Test-SameValue $s.type $x.Type)) { $problems += ('type=<' + (Show-Value $s.type) + '> expected <' + (Show-Value $x.Type) + '>') }
    if (-not (Test-SameValue $s.doc $x.Doc)) { $problems += ('doc=<' + (Show-Value $s.doc) + '> expected <' + (Show-Value $x.Doc) + '>') }
    $sp = $s.span
    if (-not (($sp.startLine -eq $x.SL) -and ($sp.startColumn -eq $x.SC) -and ($sp.endLine -eq $x.EL) -and ($sp.endColumn -eq $x.EC))) {
        $problems += ('span lines/cols=<' + $sp.startLine + ':' + $sp.startColumn + '-' + $sp.endLine + ':' + $sp.endColumn + '> expected <' + $x.SL + ':' + $x.SC + '-' + $x.EL + ':' + $x.EC + '>')
    }
    if (-not (($sp.startOffset -eq $x.SO) -and ($sp.endOffset -eq $x.EO))) {
        $problems += ('span offsets=[' + $sp.startOffset + ',' + $sp.endOffset + ') expected [' + $x.SO + ',' + $x.EO + ')')
    }
    $skeys = @($sp.PSObject.Properties | ForEach-Object { $_.Name }) -join ','
    if ($skeys -cne 'startLine,startColumn,endLine,endColumn,startOffset,endOffset') { $problems += ('span key order=' + $skeys) }
    if ($problems.Count -eq 0) {
        Add-Pass ('symbol ' + $x.Q + ': kind/name/module/container/signature/type/doc/span all match')
    } else {
        Add-Fail ('symbol ' + $x.Q + ': ' + ($problems -join '; '))
    }
}

# Fixed key order of a complete symbol object (ASCII-only fragment).
$getIntFragment = '{"name":"get_int","qualifiedName":"src.board::Board.get_int","kind":"method","module":"src.board","container":"src.board::Board","span":{"startLine":35,"startColumn":5,"endLine":41,"endColumn":5,"startOffset":856,"endOffset":1043},"doc":"Read an int slot, falling back to DEFAULT_HP.","signature":"func get_int(key: String) -> int","type":"int"}'
Check ($raw.Contains($getIntFragment)) 'symbols[] raw key order + exact Board.get_int fragment match the contract'
$classFragment = '{"name":"Board","qualifiedName":"src.board::Board","kind":"class","module":"src.board","container":null,"span":{"startLine":24,"startColumn":1,"endLine":47,"endColumn":1,"startOffset":595,"endOffset":1227},"doc":"A simple in-memory board.","signature":"class Board","type":null}'
Check ($raw.Contains($classFragment)) 'symbols[] null fields are emitted as JSON null (class Board fragment)'

$impKeysOk = $true
foreach ($m in @($doc.modules)) {
    foreach ($im in @($m.imports)) {
        $ikk = @($im.PSObject.Properties | ForEach-Object { $_.Name }) -join ','
        if ($ikk -cne 'kind,target,external,level,alias,wildcard,names,span') { $impKeysOk = $false }
        foreach ($nm in @($im.names)) {
            $nnk = @($nm.PSObject.Properties | ForEach-Object { $_.Name }) -join ','
            if ($nnk -cne 'name,alias') { $impKeysOk = $false }
        }
    }
}
Check $impKeysOk 'imports[] and names[] objects use the fixed contract key order'

# edges: exact sequence and every field (offsets derived from the fixture source).
$actualEdgeCount = @($doc.edges).Count
$edgeProblems = @()
if ($actualEdgeCount -ne $script:ExpectedEdges.Count) {
    $edgeProblems += ('edge count=' + $actualEdgeCount + ' expected ' + $script:ExpectedEdges.Count)
}
$edgeLimit = [Math]::Min($actualEdgeCount, $script:ExpectedEdges.Count)
for ($i = 0; $i -lt $edgeLimit; $i++) {
    $e = $doc.edges[$i]
    $x = $script:ExpectedEdges[$i]
    $srcModule = [string]$x.Source
    if ($srcModule.Contains('::')) { $srcModule = $srcModule.Substring(0, $srcModule.IndexOf('::')) }
    $expSo = Get-FixtureOffset $srcModule $x.SL $x.SC
    $expEo = Get-FixtureOffset $srcModule $x.EL $x.EC
    $ep = @()
    if (-not (Test-SameValue $e.kind $x.Kind)) { $ep += ('kind=<' + (Show-Value $e.kind) + '> expected <' + $x.Kind + '>') }
    if (-not (Test-SameValue $e.source $x.Source)) { $ep += ('source=<' + (Show-Value $e.source) + '> expected <' + $x.Source + '>') }
    if (-not (Test-SameValue $e.target $x.Target)) { $ep += ('target=<' + (Show-Value $e.target) + '> expected <' + $x.Target + '>') }
    $es = $e.span
    if (-not (($es.startLine -eq $x.SL) -and ($es.startColumn -eq $x.SC) -and ($es.endLine -eq $x.EL) -and ($es.endColumn -eq $x.EC))) {
        $ep += ('span=<' + $es.startLine + ':' + $es.startColumn + '-' + $es.endLine + ':' + $es.endColumn + '> expected <' + $x.SL + ':' + $x.SC + '-' + $x.EL + ':' + $x.EC + '>')
    }
    if (-not (($es.startOffset -eq $expSo) -and ($es.endOffset -eq $expEo))) {
        $ep += ('span offsets=[' + $es.startOffset + ',' + $es.endOffset + ') expected [' + $expSo + ',' + $expEo + ')')
    }
    if ($ep.Count -gt 0) { $edgeProblems += ('edge[' + $i + '] ' + $x.Kind + ' ' + $x.Source + ' -> ' + $x.Target + ': ' + ($ep -join '; ')) }
}
if ($edgeProblems.Count -eq 0) {
    Add-Pass ('edges: all ' + $script:ExpectedEdges.Count + ' edges match kind/source/target/span and required sorted order')
} else {
    Add-Fail ('edges: ' + ($edgeProblems -join ' | '))
}
$callsEdgeFragment = '{"kind":"calls","source":"main::main","target":"src.board::Board.get_int","span":{"startLine":15,"startColumn":11,"endLine":15,"endColumn":26,"startOffset":456,"endOffset":471}}'
Check ($raw.Contains($callsEdgeFragment)) 'edges[] raw key order + exact call-edge fragment match the contract'

# Closure: every edge endpoint is an exported symbol (or module for imports); no duplicate edges.
$qset = @{}
foreach ($s in @($doc.symbols)) { $qset[[string]$s.qualifiedName] = $true }
$mset = @{}
foreach ($m in @($doc.modules)) { $mset[[string]$m.name] = $true }
$closureBad = 0
$edgeKeys = @{}
$dupEdges = 0
foreach ($e in @($doc.edges)) {
    if ($e.kind -eq 'imports') {
        if (-not $mset.ContainsKey([string]$e.source) -or -not $mset.ContainsKey([string]$e.target)) { $closureBad++ }
    } else {
        if (-not $qset.ContainsKey([string]$e.source) -or -not $qset.ContainsKey([string]$e.target)) { $closureBad++ }
    }
    $k = [string]$e.kind + '|' + [string]$e.source + '|' + [string]$e.target + '|' + $e.span.startOffset + '|' + $e.span.endOffset
    if ($edgeKeys.ContainsKey($k)) { $dupEdges++ } else { $edgeKeys[$k] = $true }
}
Check ($closureBad -eq 0) ('every edge endpoint is an exported symbol or module (bad=' + $closureBad + ')')
Check ($dupEdges -eq 0) ('no duplicate (kind, source, target, startOffset, endOffset) edges (dups=' + $dupEdges + ')')

# ===========================================================================
# 3. Determinism and stdout purity
# ===========================================================================
Write-Host ''
Write-Host '--- 3. determinism and --stdout purity ---'

$r = Invoke-Jadeer -Arguments @('symbols', $fixtureMain, '--sema-root', $fixtureRoot, '-o', $proj2)
Check ($r.ExitCode -eq 0 -and $r.OutBytes.Length -eq 0) ('repeat export exit=0, stdout empty (exit=' + $r.ExitCode + ')')
$bytes2 = [System.IO.File]::ReadAllBytes($proj2)
Check ([System.Linq.Enumerable]::SequenceEqual($bytes, $bytes2)) 'repeat export is byte-identical (deterministic)'

$r = Invoke-Jadeer -Arguments @('symbols', $fixtureMain, '--sema-root', $fixtureRoot, '--stdout')
Check ($r.ExitCode -eq 0) ('--stdout export exit=0 (exit=' + $r.ExitCode + ')')
Check ($r.Err.Length -eq 0) ('--stdout success leaves stderr empty (' + $r.Err.Length + ' bytes)')
Check ([System.Linq.Enumerable]::SequenceEqual($bytes, $r.OutBytes)) ('--stdout bytes equal -o bytes (' + $r.OutBytes.Length + ' bytes)')

# Different cwd + absolute entry/root -> identical bytes (no absolute paths leak).
$absEntry = (Resolve-Path -LiteralPath $fixtureMain).Path
$absRoot = (Resolve-Path -LiteralPath $fixtureRoot).Path
$otherCwd = Join-Path $script:Work 'other-cwd'
New-Item -ItemType Directory -Force -Path $otherCwd | Out-Null
$r = Invoke-Jadeer -Arguments @('symbols', $absEntry, '--sema-root', $absRoot, '-o', $proj3) -Cwd $otherCwd
Check ($r.ExitCode -eq 0 -and $r.OutBytes.Length -eq 0) ('export from another cwd with absolute paths exit=0 (exit=' + $r.ExitCode + ')')
$bytes3 = [System.IO.File]::ReadAllBytes($proj3)
Check ([System.Linq.Enumerable]::SequenceEqual($bytes, $bytes3)) 'export is byte-identical across cwd / absolute-path spellings'
Check (-not $raw.Contains([string]$script:Repo) -and -not $raw.Contains($absRoot) -and -not $raw.Contains($absEntry)) 'project document contains no absolute paths'

# Options may appear before the entry.
$r = Invoke-Jadeer -Arguments @('symbols', '--stdout', $fixtureMain, '--sema-root', $fixtureRoot)
Check ($r.ExitCode -eq 0 -and [System.Linq.Enumerable]::SequenceEqual($bytes, $r.OutBytes)) 'options before the entry are accepted (--stdout entry --sema-root root)'

# ===========================================================================
# 4. Single-file mode + zero symbols
# ===========================================================================
Write-Host ''
Write-Host '--- 4. single-file mode and the empty fixture ---'

$helloOut = Join-Path $script:Work 'hello.json'
$r = Invoke-Jadeer -Arguments @('symbols', $hello, '-o', $helloOut)
Check ($r.ExitCode -eq 0 -and $r.OutBytes.Length -eq 0) ('single-file hello.jde exit=0, stdout empty (exit=' + $r.ExitCode + ')')
if (Test-Path -LiteralPath $helloOut -PathType Leaf) {
    $hraw = [System.Text.Encoding]::UTF8.GetString([System.IO.File]::ReadAllBytes($helloOut))
    $h = $hraw | ConvertFrom-Json
    Check ($h.mode -ceq 'single') ('hello mode = ' + $h.mode)
    Check ($h.entry -ceq 'hello') ('hello entry = ' + $h.entry)
    Check (@($h.files).Count -eq 1 -and $h.files[0].path -ceq 'hello.jde' -and $h.files[0].module -ceq 'hello') 'hello files = [{hello.jde, hello}]'
    Check (@($h.modules).Count -eq 1 -and $h.modules[0].name -ceq 'hello' -and $h.modules[0].file -ceq 'hello.jde' -and $null -eq $h.modules[0].doc -and @($h.modules[0].imports).Count -eq 0) 'hello modules = [{hello, hello.jde, doc null, imports []}]'
    Check (@($h.symbols).Count -eq 1) ('hello symbols.Count = ' + @($h.symbols).Count)
    $hs = $h.symbols[0]
    Check ($hs.qualifiedName -ceq 'hello::main') ('hello symbols[0].qualifiedName = ' + $hs.qualifiedName)
    Check ($hs.name -ceq 'main' -and $hs.kind -ceq 'function' -and $null -eq $hs.container -and $null -eq $hs.doc -and $hs.module -ceq 'hello') 'hello symbols[0] core fields (function main in module hello, container null, doc null)'
    Check ($hs.signature -ceq 'func main() -> void' -and $hs.type -ceq 'void') ('hello signature/type = ' + $hs.signature + ' / ' + $hs.type)
    $hsp = $hs.span
    Check (($hsp.startLine -eq 1) -and ($hsp.startColumn -eq 1) -and ($hsp.endLine -eq 3) -and ($hsp.endColumn -eq 1) -and ($hsp.startOffset -eq 0) -and ($hsp.endOffset -eq 37)) ('hello span = ' + $hsp.startLine + ':' + $hsp.startColumn + '-' + $hsp.endLine + ':' + $hsp.endColumn + ' [' + $hsp.startOffset + ',' + $hsp.endOffset + ')')
    Check (@($h.edges).Count -eq 0) ('hello edges.Count = ' + @($h.edges).Count)
    Check (-not $hraw.Contains([string]$script:Repo)) 'single-file document contains no absolute path'
    Check ($hraw.StartsWith('{"schemaVersion":1,"format":"jadeer-symbols","mode":"single","entry":"hello","files":[{"path":"hello.jde","module":"hello"}],"modules":[{"name":"hello","file":"hello.jde","doc":null,"imports":[]}],"symbols":[{"name":"main"')) 'single-file document uses the same fixed key order'
} else {
    Add-Fail 'hello.json was not written'
}

$emptyOut = Join-Path $script:Work 'empty.json'
$r = Invoke-Jadeer -Arguments @('symbols', $fixtureEmpty, '-o', $emptyOut)
Check ($r.ExitCode -eq 0 -and $r.OutBytes.Length -eq 0 -and $r.Err.Length -eq 0) ('zero-symbol empty.jde exit=0, stdout/stderr empty (exit=' + $r.ExitCode + ')')
if (Test-Path -LiteralPath $emptyOut -PathType Leaf) {
    $eraw = [System.Text.Encoding]::UTF8.GetString([System.IO.File]::ReadAllBytes($emptyOut))
    $e = $eraw | ConvertFrom-Json
    Check ($e.mode -ceq 'single' -and $e.entry -ceq 'empty') ('empty mode/entry = ' + $e.mode + '/' + $e.entry)
    Check (@($e.symbols).Count -eq 0 -and @($e.edges).Count -eq 0) ('empty symbols=[], edges=[] (symbols=' + @($e.symbols).Count + ', edges=' + @($e.edges).Count + ')')
    Check (@($e.files).Count -eq 1 -and $e.files[0].path -ceq 'empty.jde' -and @($e.modules).Count -eq 1 -and $e.modules[0].name -ceq 'empty' -and $null -eq $e.modules[0].doc) 'empty files/modules are present with doc=null'
    Check ($eraw.Contains('"files":[{"path":"empty.jde","module":"empty"}]') -and $eraw.Contains('"symbols":[]') -and $eraw.Contains('"edges":[]')) 'empty document keeps all 8 required keys and empty arrays'
} else {
    Add-Fail 'empty.json was not written'
}

# Single-file interface dynamic dispatch: `$iface$<Owner>$<name>` slots are turned
# into `<Owner>.<name>` and normalized with the file's module name (contract 6.8/6.9).
$ifaceSingle = Join-Path $script:Repo 'compiler\fixtures\symbols_json_single\iface_single.jde'
$ifaceOut = Join-Path $script:Work 'iface_single.json'
if (-not (Test-Path -LiteralPath $ifaceSingle -PathType Leaf)) {
    Add-Fail 'single-file interface fixture compiler/fixtures/symbols_json_single/iface_single.jde is missing'
} else {
    $r = Invoke-Jadeer -Arguments @('symbols', $ifaceSingle, '-o', $ifaceOut)
    Check ($r.ExitCode -eq 0 -and $r.OutBytes.Length -eq 0 -and $r.Err.Length -eq 0) ('single-file interface fixture exit=0, stdout/stderr empty (exit=' + $r.ExitCode + ')')
    if (Test-Path -LiteralPath $ifaceOut -PathType Leaf) {
        $iface = [System.Text.Encoding]::UTF8.GetString([System.IO.File]::ReadAllBytes($ifaceOut)) | ConvertFrom-Json
        Check ($iface.mode -ceq 'single' -and $iface.entry -ceq 'iface_single') ('interface fixture mode/entry = ' + $iface.mode + '/' + $iface.entry)
        Check (@($iface.symbols).Count -eq 5) ('interface fixture symbols.Count = ' + @($iface.symbols).Count)
        $ifaceCall = @($iface.edges | Where-Object { $_.kind -eq 'calls' -and $_.source -eq 'iface_single::main' -and $_.target -eq 'iface_single::Greeter.greet' })
        Check ($ifaceCall.Count -eq 1) ('single-file iface_method slot resolves and normalizes: main -> iface_single::Greeter.greet (found=' + $ifaceCall.Count + ')')
        Check (@($iface.edges | Where-Object { $_.kind -eq 'calls' -and $_.target -eq 'iface_single::Person' }).Count -eq 1) 'single-file new call target is normalized to iface_single::Person'
        Check (@($iface.edges | Where-Object { $_.kind -eq 'implements' -and $_.source -eq 'iface_single::Person' -and $_.target -eq 'iface_single::Greeter' }).Count -eq 1) 'single-file implements edge resolves locally (Person -> Greeter)'
        $ifaceQ = @{}
        foreach ($s in @($iface.symbols)) { $ifaceQ[[string]$s.qualifiedName] = $s }
        Check ($ifaceQ.ContainsKey('iface_single::Greeter.greet') -and $ifaceQ['iface_single::Greeter.greet'].signature -ceq 'func greet(name: String) -> String' -and $ifaceQ['iface_single::Greeter.greet'].container -ceq 'iface_single::Greeter') 'single-file interface method qname/container/signature are normalized'
    } else {
        Add-Fail 'iface_single.json was not written'
    }
}

# ===========================================================================
# 5. Failure matrix (exit 2 / 3 / 4; stdout always empty; -o target untouched)
# ===========================================================================
Write-Host ''
Write-Host '--- 5. failure matrix ---'

$sentinel = Join-Path $script:Work 'sentinel.json'
$absent = Join-Path $script:Work 'should-not-exist.json'
$failDir = Join-Path $script:Work 'failcases'
New-Item -ItemType Directory -Force -Path $failDir | Out-Null

# exit 2 -- usage errors
Check-Failure @('symbols') 2 'missing entry' | Out-Null
Set-Sentinel $sentinel
Check-Failure @('symbols', $fixtureMain, '--sema-root', $fixtureRoot) 2 'neither -o nor --stdout' | Out-Null
Check-Failure @('symbols', $fixtureMain, '--sema-root', $fixtureRoot, '--stdout', '-o', $sentinel) 2 'both -o and --stdout' $sentinel | Out-Null
Check-Failure @('symbols', $fixtureMain, '--sema-root', $fixtureRoot, '--json') 2 'unsupported --json' | Out-Null
Check-Failure @('symbols', $fixtureMain, '--sema-root', $fixtureRoot, '--diagnostics-json', $sentinel) 2 'unsupported --diagnostics-json' $sentinel | Out-Null
Check-Failure @('symbols', $fixtureMain, '--sema-root', $fixtureRoot, '--pretty') 2 'unsupported --pretty' | Out-Null
Check-Failure @('symbols', $fixtureMain, '--sema-root', $fixtureRoot, '-o') 2 '-o without a value' | Out-Null
Check-Failure @('symbols', $fixtureMain, '--sema-root', $fixtureRoot, '--stdout', '--stdout') 2 'duplicate --stdout' | Out-Null
Check-Failure @('symbols', $fixtureMain, '--sema-root', $fixtureRoot, '-o', $sentinel, '-o', $sentinel) 2 'duplicate -o' $sentinel | Out-Null
Check-Failure @('symbols', $fixtureMain, '--sema-root', $fixtureRoot, '--sema-root', $fixtureRoot, '--stdout') 2 'duplicate --sema-root' | Out-Null
Check-Failure @('symbols', $fixtureMain, '--sema-root', $fixtureRoot, '-o', '') 2 'empty -o value' | Out-Null
Check (Test-Path -LiteralPath $failDir -PathType Container) 'scratch directory still present after usage errors'

$mainHashBefore = (Get-FileHash -LiteralPath $fixtureMain -Algorithm SHA256).Hash
Check-Failure @('symbols', $fixtureMain, '--sema-root', $fixtureRoot, '-o', $fixtureMain) 2 '-o equals the entry file' | Out-Null
Check-Failure @('symbols', $fixtureMain, '--sema-root', $fixtureRoot, '-o', $fixtureRoot) 2 '-o equals the --sema-root directory' | Out-Null
$mainHashAfter = (Get-FileHash -LiteralPath $fixtureMain -Algorithm SHA256).Hash
Check ($mainHashBefore -ceq $mainHashAfter) 'entry file was not modified by the -o path-collision cases'
Check (Test-Path -LiteralPath $fixtureRoot -PathType Container) '--sema-root is still a directory after the -o path-collision case'

# exit 3 -- environment / input / output errors
Check-Failure @('symbols', (Join-Path $fixtureRoot 'no_such_file.jde'), '--stdout') 3 'entry file does not exist' | Out-Null
Check-Failure @('symbols', $fixtureMain, '--sema-root', (Join-Path $script:Work 'no_such_root'), '--stdout') 3 '--sema-root does not exist' | Out-Null
Check-Failure @('symbols', $fixtureMain, '--sema-root', $fixtureRoot, '-o', (Join-Path $script:Work 'no_such_parent\x.json')) 3 '-o parent directory does not exist' | Out-Null
Check-Failure @('symbols', $fixtureMain, '--sema-root', $fixtureRoot, '-o', $script:Work) 3 '-o target is a directory' | Out-Null
Check-Failure @('symbols', $semaUndefined, '-o', $sentinel) 4 'Sema error with existing -o target' $sentinel | Out-Null
Check-Failure @('symbols', $semaUndefined, '--stdout') 4 'Sema error with --stdout' | Out-Null
Check-Failure @('symbols', $parseBroken, '--stdout') 4 'parse error with --stdout' | Out-Null
Check-Failure @('symbols', $hello, '--sema-root', $fixtureRoot, '-o', $sentinel) 4 'entry outside --sema-root with existing -o target' $sentinel | Out-Null

# Outside-root diagnostics keep the EntryOutsideSemaRoot code on stderr.
$r = Invoke-Jadeer -Arguments @('symbols', $hello, '--sema-root', $fixtureRoot, '--stdout')
Check ($r.ExitCode -eq 4 -and $r.OutBytes.Length -eq 0 -and $r.Err -match 'EntryOutsideSemaRoot') 'outside-root failure mentions EntryOutsideSemaRoot on stderr'

# Sema failure must not create a previously absent -o target.
if (Test-Path -LiteralPath $absent) { Remove-Item -LiteralPath $absent -Force }
$r = Invoke-Jadeer -Arguments @('symbols', $semaUndefined, '-o', $absent)
Check (($r.ExitCode -eq 4) -and ($r.OutBytes.Length -eq 0) -and -not (Test-Path -LiteralPath $absent)) 'compile failure does not create a previously absent -o target'

# Missing imported module -> exit 3 (I/O error inside the compiler), target untouched.
$missingDir = Join-Path $script:Work 'missing-import-project'
New-Item -ItemType Directory -Force -Path $missingDir | Out-Null
[System.IO.File]::WriteAllText((Join-Path $missingDir 'main.jde'), "from missing import X`n`nfunc main() -> void:`n    pass`n", [System.Text.Encoding]::ASCII)
Check-Failure @('symbols', (Join-Path $missingDir 'main.jde'), '--sema-root', $missingDir, '-o', $sentinel) 3 'missing imported module (I/O error)' $sentinel | Out-Null

# Sentinel file still intact and target hashes unchanged after all failure cases.
Check (Test-Sentinel $sentinel) 'sentinel target still contains KEEP-ME after every failure case'

# No half-written temp files remain next to the output targets.
$leftovers = @(Get-ChildItem -LiteralPath $script:Work -Recurse -Force -File -ErrorAction SilentlyContinue | Where-Object { $_.Name -like '*.jadeer-tmp-*' })
Check ($leftovers.Count -eq 0) ('no *.jadeer-tmp-* leftovers under the scratch directory (found=' + $leftovers.Count + ')')

# ===========================================================================
# 6. Extended fixture: generics, traits, interfaces, signals, docs, aliases
# ===========================================================================
Write-Host ''
Write-Host '--- 6. extended fixture (generics / traits / interfaces / signals / docs) ---'

$extraRoot = Join-Path $script:Repo 'compiler\fixtures\symbols_json_extra'
$extraOut = Join-Path $script:Work 'extra.json'
$extraOut2 = Join-Path $script:Work 'extra2.json'
if (-not (Test-Path -LiteralPath (Join-Path $extraRoot 'main.jde') -PathType Leaf)) {
    Add-Fail 'extended fixture compiler/fixtures/symbols_json_extra/main.jde is missing'
} else {
    $r = Invoke-Jadeer -Arguments @('symbols', (Join-Path $extraRoot 'main.jde'), '--sema-root', $extraRoot, '-o', $extraOut)
    Check ($r.ExitCode -eq 0 -and $r.OutBytes.Length -eq 0 -and $r.Err.Length -eq 0) ('extended fixture export exit=0, stdout/stderr empty (exit=' + $r.ExitCode + ')')
    if (Test-Path -LiteralPath $extraOut -PathType Leaf) {
        $extraRaw = [System.Text.Encoding]::UTF8.GetString([System.IO.File]::ReadAllBytes($extraOut))
        $extra = $extraRaw | ConvertFrom-Json
        $extraQ = @{}
        foreach ($s in @($extra.symbols)) { $extraQ[[string]$s.qualifiedName] = $s }
        Check ($extra.mode -ceq 'project' -and $extra.entry -ceq 'main') ('extended mode/entry = ' + $extra.mode + '/' + $extra.entry)
        Check (@($extra.files).Count -eq 5 -and (@($extra.files | ForEach-Object { $_.path }) -join ',') -ceq 'aliases.jde,errors.jde,main.jde,mixins.jde,shapes.jde') ('extended files sorted by path: ' + (@($extra.files | ForEach-Object { $_.path }) -join ','))
        Check (@($extra.modules).Count -eq 5 -and (@($extra.modules | ForEach-Object { $_.name }) -join ',') -ceq 'aliases,errors,main,mixins,shapes') ('extended modules sorted by name: ' + (@($extra.modules | ForEach-Object { $_.name }) -join ','))
        Check (@($extra.symbols).Count -eq 60) ('extended symbols.Count = ' + @($extra.symbols).Count)
        Check (@($extra.edges).Count -eq 31) ('extended edges.Count = ' + @($extra.edges).Count)

        $extraSymChecks = @(
            @{ Q = 'mixins::identity'; F = 'kind'; V = 'function' },
            @{ Q = 'mixins::identity'; F = 'signature'; V = 'func identity[T](value: T) -> T' },
            @{ Q = 'mixins::identity'; F = 'type'; V = 'T' },
            @{ Q = 'mixins::identity'; F = 'doc'; V = 'Generic identity helper.' },
            @{ Q = 'mixins::pair'; F = 'signature'; V = 'func pair[A, B](a: A, b: B) -> Tuple[A, B]' },
            @{ Q = 'mixins::pair'; F = 'type'; V = 'Tuple[A, B]' },
            @{ Q = 'mixins::collect'; F = 'signature'; V = 'func collect(first: int, *rest: int, **kw: String) -> int' },
            @{ Q = 'mixins::fill'; F = 'signature'; V = 'func fill(out acc: int, n: int) -> int' },
            @{ Q = 'shapes::Shape'; F = 'kind'; V = 'class' },
            @{ Q = 'shapes::Shape'; F = 'signature'; V = 'abstract class Shape[T: int]' },
            @{ Q = 'shapes::Shape.area'; F = 'signature'; V = 'func area(scale: float) -> float' },
            @{ Q = 'shapes::Shape.area'; F = 'container'; V = 'shapes::Shape' },
            @{ Q = 'shapes::Shape.tag'; F = 'signature'; V = 'static func tag[N](name: N) -> String' },
            @{ Q = 'shapes::Shape.note'; F = 'signature'; V = 'var note: String?' },
            @{ Q = 'shapes::Shape.note'; F = 'type'; V = 'String?' },
            @{ Q = 'shapes::Shape.dimensions'; F = 'signature'; V = 'static var dimensions: int' },
            @{ Q = 'shapes::Shape.KIND'; F = 'kind'; V = 'const' },
            @{ Q = 'shapes::Shape.KIND'; F = 'signature'; V = 'const KIND: int' },
            @{ Q = 'shapes::Rect.bounds'; F = 'signature'; V = 'func bounds() -> Tuple[int, ...]' },
            @{ Q = 'shapes::Rect.bounds'; F = 'type'; V = 'Tuple[int, ...]' },
            @{ Q = 'mixins::Dog.tag'; F = 'name'; V = 'tag' },
            @{ Q = 'mixins::Dog.tag'; F = 'container'; V = 'mixins::Dog' },
            @{ Q = 'mixins::Dog.tag'; F = 'signature'; V = 'func Tagged.tag() -> String' },
            @{ Q = 'mixins::Loud'; F = 'kind'; V = 'trait' },
            @{ Q = 'mixins::Loud'; F = 'signature'; V = 'trait Loud' },
            @{ Q = 'mixins::Loud.volume'; F = 'kind'; V = 'field' },
            @{ Q = 'mixins::Loud.shouted'; F = 'kind'; V = 'signal' },
            @{ Q = 'mixins::Loud.shouted'; F = 'signature'; V = 'signal shouted(level: int)' },
            @{ Q = 'mixins::Dog.barked'; F = 'kind'; V = 'signal' },
            @{ Q = 'mixins::Dog.barked'; F = 'signature'; V = 'signal barked(volume: int, times: int)' },
            @{ Q = 'mixins::Named.name'; F = 'kind'; V = 'property' },
            @{ Q = 'mixins::Named.name'; F = 'signature'; V = 'var name: String' },
            @{ Q = 'mixins::Worker.work'; F = 'signature'; V = 'async func work() -> int' },
            @{ Q = 'mixins::WorkerImpl.work'; F = 'signature'; V = 'func work() -> int' },
            @{ Q = 'mixins::DocCases.a'; F = 'doc'; V = 'Attached doc for a.' },
            @{ Q = 'mixins::DocCases.b'; F = 'doc'; V = $null },
            @{ Q = 'mixins::DocCases.c'; F = 'doc'; V = 'Attached doc for c.' },
            @{ Q = 'mixins::DocCases.heading'; F = 'doc'; V = '# Heading with three hashes.' },
            @{ Q = 'mixins::DocCases.paragraphs'; F = 'doc'; V = ("Paragraph one.`n`nParagraph two with trailing space   ") },
            @{ Q = 'errors::AppError'; F = 'kind'; V = 'class' },
            @{ Q = 'errors::guard'; F = 'signature'; V = 'func guard(flag: bool) -> String' },
            @{ Q = 'aliases::aliased'; F = 'signature'; V = 'func aliased(n: int) -> int' }
        )
        foreach ($c in $extraSymChecks) {
            if (-not $extraQ.ContainsKey([string]$c.Q)) { Add-Fail ('extended symbol missing: ' + $c.Q); continue }
            $s = $extraQ[[string]$c.Q]
            $actual = $s.($c.F)
            if (Test-SameValue $actual $c.V) {
                Add-Pass ('extended symbol ' + $c.Q + ' ' + $c.F + ' = ' + (Show-Value $c.V))
            } else {
                Add-Fail ('extended symbol ' + $c.Q + ' ' + $c.F + ': expected <' + (Show-Value $c.V) + '>, got <' + (Show-Value $actual) + '>')
            }
        }
        Check (-not $extraQ.ContainsKey('mixins::Dog.volume')) 'trait-copied member (Dog.volume) is not exported as a symbol'
        Check (-not $extraQ.ContainsKey('mixins::Dog.speak')) 'trait-copied method (Dog.speak) is not exported as a symbol'

        # Generic signatures/type annotations must come from the un-erased AST (lowering
        # clears type_params and rewrites types in place; the exporter re-parses the source).
        Check (-not (@($extra.symbols | Where-Object { $_.signature -match '\[T\]|\[N\]|\[A, B\]' -and $_.signature -match '\(value: any\)' }).Count -gt 0)) 'generic signatures are not erased to any in the exported document'

        $mExtended = @{}
        foreach ($m in @($extra.modules)) { $mExtended[[string]$m.name] = $m }
        $expShapesDoc = 'shapes.jde ' + $script:EmDash + ' generic, abstract, enum and applied-type signature coverage.' + "`n`n" + 'Module doc paragraph two.'
        $expMixinsDoc = 'mixins.jde ' + $script:EmDash + ' traits, interfaces, signals, imports and doc-comment rules.' + "`n`n" + 'Module documentation for the mixins module.'
        $expExtraMainDoc = 'main.jde ' + $script:EmDash + ' entry of the extra symbols-export coverage fixture.'
        Check ($mExtended['shapes'].doc -ceq $expShapesDoc) 'extended module doc shapes (blank line separates module doc from attached class doc)'
        Check ($mExtended['mixins'].doc -ceq $expMixinsDoc) 'extended module doc mixins'
        Check ($mExtended['main'].doc -ceq $expExtraMainDoc) 'extended module doc main'

        $mixImports = @($mExtended['mixins'].imports)
        Check ($mixImports.Count -eq 4) ('mixins imports.Count = ' + $mixImports.Count)
        $impRows = @($mixImports | ForEach-Object { $_.kind + '|' + $_.target + '|' + [string]$_.level + '|' + [string]$_.external + '|' + [string]$_.alias + '|' + [string]$_.wildcard })
        $impRowsText = $impRows -join ';'
        $expImpRows = 'from|shapes|1|False||False;from|shapes|1|False||False;module|shapes|0|False|shape_ns|False;from|std.async|0|True||False'
        Check ($impRowsText -ceq $expImpRows) ('mixins imports preserve source order and level/external/alias/wildcard fields: ' + $impRowsText)
        $shapeAliasImp = @($mixImports | Where-Object { $_.kind -eq 'from' -and @($_.names | Where-Object { $_.name -eq 'Shape' -and $_.alias -eq 'ShapeBase' }).Count -eq 1 })
        Check ($shapeAliasImp.Count -eq 1) 'extended import names keep the alias (Shape as ShapeBase)'
        $stdAsyncImp = @($mixImports | Where-Object { $_.target -eq 'std.async' -and $_.external -eq $true })
        Check ($stdAsyncImp.Count -eq 1 -and @($stdAsyncImp[0].names).Count -eq 1 -and $stdAsyncImp[0].names[0].name -ceq 'yield_now') 'std.async import is external=true and keeps its names (no imports edge)'

        $mainImports = @($mExtended['main'].imports)
        $wildImp = @($mainImports | Where-Object { $_.wildcard -eq $true -and $_.target -eq 'mixins' })
        Check ($wildImp.Count -eq 1 -and @($wildImp[0].names).Count -eq 0) 'wildcard import (from mixins import *) has wildcard=true and names=[]'
        $aliasImports = @($mExtended['aliases'].imports)
        Check ($aliasImports.Count -eq 1 -and @($aliasImports[0].names).Count -eq 2 -and $aliasImports[0].names[0].name -ceq 'identity' -and $aliasImports[0].names[0].alias -ceq 'ident' -and $aliasImports[0].names[1].name -ceq 'fill' -and $aliasImports[0].names[1].alias -ceq 'set_out') 'from-import alias names are recorded in source order'

        $extraEdgeChecks = @(
            @{ K = 'extends'; S = 'shapes::Rect'; T = 'shapes::Shape' },
            @{ K = 'extends'; S = 'mixins::Sized'; T = 'mixins::Named' },
            @{ K = 'implements'; S = 'mixins::Dog'; T = 'mixins::Sized' },
            @{ K = 'implements'; S = 'mixins::Dog'; T = 'mixins::Tagged' },
            @{ K = 'implements'; S = 'mixins::WorkerImpl'; T = 'mixins::Worker' },
            @{ K = 'uses'; S = 'mixins::VeryLoud'; T = 'mixins::Loud' },
            @{ K = 'uses'; S = 'mixins::Dog'; T = 'mixins::VeryLoud' },
            @{ K = 'calls'; S = 'errors::fail'; T = 'errors::AppError' },
            @{ K = 'calls'; S = 'errors::guard'; T = 'errors::fail' },
            @{ K = 'calls'; S = 'main::main'; T = 'errors::guard' },
            @{ K = 'calls'; S = 'main::main'; T = 'mixins::Dog' },
            @{ K = 'calls'; S = 'main::main'; T = 'mixins::identity' },
            @{ K = 'calls'; S = 'main::main'; T = 'mixins::fill' },
            @{ K = 'calls'; S = 'main::main'; T = 'mixins::collect' },
            @{ K = 'calls'; S = 'main::main'; T = 'mixins::Dog.label' },
            @{ K = 'calls'; S = 'aliases::aliased'; T = 'mixins::identity' },
            @{ K = 'calls'; S = 'aliases::aliased_fill'; T = 'mixins::fill' },
            @{ K = 'references'; S = 'main::main'; T = 'shapes::Metric.Height' }
        )
        foreach ($ec in $extraEdgeChecks) {
            $hit = @($extra.edges | Where-Object { $_.kind -eq $ec.K -and $_.source -eq $ec.S -and $_.target -eq $ec.T }).Count
            if ($hit -ge 1) { Add-Pass ('extended edge ' + $ec.K + ' ' + $ec.S + ' -> ' + $ec.T) }
            else { Add-Fail ('extended edge missing: ' + $ec.K + ' ' + $ec.S + ' -> ' + $ec.T) }
        }
        $excExtends = @($extra.edges | Where-Object { $_.kind -eq 'extends' -and $_.source -eq 'errors::AppError' })
        Check ($excExtends.Count -eq 0) 'extends to the non-exported builtin Exception is omitted (edge closure)'
        $extraQset = @{}
        foreach ($s in @($extra.symbols)) { $extraQset[[string]$s.qualifiedName] = $true }
        $extraMset = @{}
        foreach ($m in @($extra.modules)) { $extraMset[[string]$m.name] = $true }
        $extraBad = 0
        $extraKeys = @{}
        $extraDups = 0
        foreach ($e in @($extra.edges)) {
            if ($e.kind -eq 'imports') {
                if (-not $extraMset.ContainsKey([string]$e.source) -or -not $extraMset.ContainsKey([string]$e.target)) { $extraBad++ }
            } elseif (-not $extraQset.ContainsKey([string]$e.source) -or -not $extraQset.ContainsKey([string]$e.target)) { $extraBad++ }
            $ek = [string]$e.kind + '|' + [string]$e.source + '|' + [string]$e.target + '|' + $e.span.startOffset + '|' + $e.span.endOffset
            if ($extraKeys.ContainsKey($ek)) { $extraDups++ } else { $extraKeys[$ek] = $true }
        }
        Check ($extraBad -eq 0) ('extended edges are closed over exported symbols/modules (bad=' + $extraBad + ')')
        Check ($extraDups -eq 0) ('extended edges have no duplicates (dups=' + $extraDups + ')')
        $sortedNames = @($extra.symbols | ForEach-Object { [string]$_.qualifiedName })
        $sortedCopy = [string[]]$sortedNames.Clone()
        [Array]::Sort($sortedCopy, [System.StringComparer]::Ordinal)
        Check (($sortedNames -join "`n") -ceq ($sortedCopy -join "`n")) 'extended symbols are sorted by qualifiedName'

        $r = Invoke-Jadeer -Arguments @('symbols', (Join-Path $extraRoot 'main.jde'), '--sema-root', $extraRoot, '-o', $extraOut2)
        Check ($r.ExitCode -eq 0 -and [System.Linq.Enumerable]::SequenceEqual([System.IO.File]::ReadAllBytes($extraOut), [System.IO.File]::ReadAllBytes($extraOut2))) 'extended fixture export is byte-identical on a repeat run'
    } else {
        Add-Fail 'extra.json was not written'
    }
}

# ===========================================================================
# 7. Optional real-library coverage (read-only inputs under S:\jadeer-libs)
# ===========================================================================
Write-Host ''
Write-Host '--- 7. optional real-library coverage ---'

if ($SkipRealLibs) {
    Write-Host '[SKIP] real-library checks skipped by -SkipRealLibs'
} else {
    $smRoot = 'S:\jadeer-libs\state-manager'
    $bbRoot = 'S:\jadeer-libs\blackboard'
    if ((Test-Path -LiteralPath (Join-Path $smRoot 'main.jde') -PathType Leaf) -and (Test-Path -LiteralPath (Join-Path $bbRoot 'main.jde') -PathType Leaf)) {
        $smOut = Join-Path $script:Work 'state-manager.json'
        $r = Invoke-Jadeer -Arguments @('symbols', (Join-Path $smRoot 'main.jde'), '--sema-root', $smRoot, '-o', $smOut)
        Check ($r.ExitCode -eq 0 -and $r.OutBytes.Length -eq 0) ('state-manager export exit=0, stdout empty (exit=' + $r.ExitCode + ')')
        if (Test-Path -LiteralPath $smOut -PathType Leaf) {
            $sm = [System.Text.Encoding]::UTF8.GetString([System.IO.File]::ReadAllBytes($smOut)) | ConvertFrom-Json
            $smQ = @{}
            foreach ($s in @($sm.symbols)) { $smQ[[string]$s.qualifiedName] = $s }
            Check ($sm.mode -ceq 'project' -and $sm.entry -ceq 'main') ('state-manager mode/entry = ' + $sm.mode + '/' + $sm.entry)
            $ifaceOk = $smQ.ContainsKey('src.state_machine_like::StateMachineLike') -and ($smQ['src.state_machine_like::StateMachineLike'].kind -ceq 'interface')
            Check $ifaceOk ('state-manager has interface src.state_machine_like::StateMachineLike (symbols=' + @($sm.symbols).Count + ')')
            $membersOk = $true
            foreach ($mn in @('start', 'send', 'update', 'current')) {
                $qn = 'src.state_machine_like::StateMachineLike.' + $mn
                if (-not $smQ.ContainsKey($qn) -or $smQ[$qn].kind -ceq 'method' -eq $false) { $membersOk = $false }
            }
            Check $membersOk 'StateMachineLike exports methods start/send/update/current'
            $implOk = (@($sm.edges | Where-Object { $_.kind -eq 'implements' -and $_.source -eq 'src.state_machine::StateMachine' -and $_.target -eq 'src.state_machine_like::StateMachineLike' }).Count -ge 1)
            Check $implOk ('state-manager has implements edge StateMachine -> StateMachineLike (edges=' + @($sm.edges).Count + ')')
            Check ($smQ.ContainsKey('src.state_machine::StateMachine') -and $smQ['src.state_machine::StateMachine'].kind -ceq 'class') 'state-manager has class src.state_machine::StateMachine'
        } else { Add-Fail 'state-manager.json was not written' }

        $bbOut = Join-Path $script:Work 'blackboard.json'
        $r = Invoke-Jadeer -Arguments @('symbols', (Join-Path $bbRoot 'main.jde'), '--sema-root', $bbRoot, '-o', $bbOut)
        Check ($r.ExitCode -eq 0 -and $r.OutBytes.Length -eq 0) ('blackboard export exit=0, stdout empty (exit=' + $r.ExitCode + ')')
        if (Test-Path -LiteralPath $bbOut -PathType Leaf) {
            $bb = [System.Text.Encoding]::UTF8.GetString([System.IO.File]::ReadAllBytes($bbOut)) | ConvertFrom-Json
            $bbQ = @{}
            foreach ($s in @($bb.symbols)) { $bbQ[[string]$s.qualifiedName] = $s }
            $bbMod = @($bb.modules | Where-Object { $_.name -eq 'src.blackboard' })[0]
            Check ($null -ne $bbMod -and $null -ne $bbMod.doc -and $bbMod.doc.StartsWith('src/blackboard.jde ' + $script:EmDash) -and $bbMod.doc.Contains("`n")) 'blackboard module doc is a multi-line doc comment'
            Check ($bbQ.ContainsKey('src.blackboard::Blackboard') -and $bbQ['src.blackboard::Blackboard'].kind -ceq 'class' -and $bbQ.ContainsKey('src.blackboard::BlackboardScope') -and $bbQ['src.blackboard::BlackboardScope'].kind -ceq 'class') 'blackboard exports classes Blackboard and BlackboardScope'
            Check ($bbQ.ContainsKey('src.blackboard::Blackboard._strings') -and $bbQ['src.blackboard::Blackboard._strings'].kind -ceq 'field' -and $bbQ.ContainsKey('src.blackboard::KIND_MISSING') -and $bbQ['src.blackboard::KIND_MISSING'].kind -ceq 'const') 'blackboard exports fields (_strings) and consts (KIND_MISSING)'
            $ga = $bbQ['src.blackboard::Blackboard.get_any']
            $so = $bbQ['src.blackboard::Blackboard.set_object']
            Check ($null -ne $ga -and $ga.doc -ceq 'Any stored value, or null when the key is missing.' -and $null -ne $so -and $so.doc -ceq 'Object writes always count as a change (no deep equality / identity guess).') 'blackboard method docs get_any/set_object are reconstructed'
            Check (@($bb.edges | Where-Object { $_.kind -eq 'references' }).Count -gt 0 -and @($bb.edges | Where-Object { $_.kind -eq 'calls' }).Count -gt 0) ('blackboard export contains calls/references edges (edges=' + @($bb.edges).Count + ')')
            $bbRaw = [System.Text.Encoding]::UTF8.GetString([System.IO.File]::ReadAllBytes($bbOut))
            Check (-not $bbRaw.Contains([string]$bbRoot)) 'blackboard document contains no absolute input path'
        } else { Add-Fail 'blackboard.json was not written' }

        # Determinism on a real library.
        $smOut2 = Join-Path $script:Work 'state-manager-2.json'
        $r = Invoke-Jadeer -Arguments @('symbols', (Join-Path $smRoot 'main.jde'), '--sema-root', $smRoot, '-o', $smOut2)
        Check ($r.ExitCode -eq 0 -and [System.Linq.Enumerable]::SequenceEqual([System.IO.File]::ReadAllBytes($smOut), [System.IO.File]::ReadAllBytes($smOut2))) 'state-manager export is byte-identical on a repeat run'
    } else {
        Write-Host '[SKIP] S:\jadeer-libs\state-manager or blackboard not present on this machine'
    }
}

# ===========================================================================
# Summary
# ===========================================================================
Write-Host ''
Write-Host ('jadeer-symbols-smoke: {0} assertions, {1} failed' -f $script:Checks, $script:Failures)
if ($script:Failures -gt 0) {
    Write-Host ('scratch directory kept for diagnosis: ' + $script:Work) -ForegroundColor Red
    exit 1
}
if ($script:CreatedWorkRoot -and -not $Keep) {
    Remove-Item -LiteralPath $script:Work -Recurse -Force -ErrorAction SilentlyContinue
}
Write-Host ('jadeer-symbols-smoke: ALL {0} ASSERTIONS PASS' -f $script:Checks)
exit 0
