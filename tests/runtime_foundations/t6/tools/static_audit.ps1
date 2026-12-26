# t6 static / differential audit (read-only against the working tree and git HEAD).
# Verifies append-only host table, unchanged ABI/header surface, untouched fixed point
# and unchanged old artefacts. Prints "[PASS]"/"[FAIL]" lines and exits non-zero on FAIL.
# Usage: powershell -NoProfile -ExecutionPolicy Bypass -File tests\runtime_foundations\t6\tools\static_audit.ps1
$ErrorActionPreference = 'Stop'
$script:Fail = 0
$script:Pass = 0
function Report([bool]$Ok, [string]$Label) {
    if ($Ok) { $script:Pass++; Write-Host ("[PASS] " + $Label) }
    else { $script:Fail++; Write-Host ("[FAIL] " + $Label) -ForegroundColor Red }
}
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..\..')).Path
$orig = Get-Location
Set-Location $repo
try {
    # ---- host table append-only: first block (old 100 rows + comments) identical to HEAD
    $baseText = (& git show HEAD:runtime-native/src/host_builtins.c) -join "`n"
    $curText = [IO.File]::ReadAllText((Join-Path $repo 'runtime-native\src\host_builtins.c'))
    $rx = '(?s)const JHostBuiltinDesc j_host_core_table\[\d+\] = \{(.*?)\n\};'
    $bm = [regex]::Match($baseText.Replace("`r`n", "`n"), $rx)
    $cm = [regex]::Match($curText.Replace("`r`n", "`n"), $rx)
    $bLines = @($bm.Groups[1].Value -split "`n" | ForEach-Object { $_.Trim() } | Where-Object { $_ -ne '' })
    $cLines = @($cm.Groups[1].Value -split "`n" | ForEach-Object { $_.Trim() } | Where-Object { $_ -ne '' })
    $oldRows = @($bLines | Where-Object { $_ -like '{*' })
    $curRows = @($cLines | Where-Object { $_ -like '{*' })
    $prefixOk = ($oldRows.Count -eq 100) -and ($curRows.Count -eq 148)
    for ($i = 0; $i -lt [Math]::Min($oldRows.Count, $curRows.Count); $i++) {
        if ($oldRows[$i] -cne $curRows[$i]) { $prefixOk = $false; break }
    }
    Report $prefixOk ("old 100 host rows byte-identical to HEAD; new total rows = " + $curRows.Count)
    Report (($bLines -join "`n") -ceq ((@($cLines | Select-Object -First $bLines.Count)) -join "`n")) 'old table block (rows+comments) identical prefix'

    # ---- public header: only the 4 caps + 14 limits macros were added; no enum/tag changes
    $hdrDiff = @(& git diff --unified=0 -- runtime-native/include/jadeer_rt.h)
    $added = @($hdrDiff | Where-Object { $_ -match '^\+' -and $_ -notmatch '^\+\+\+' -and $_ -notmatch '^\+\s*(/\*|\*|//)' -and $_ -notmatch '^\+\s*$' })
    $allowed = @('J_HOST_CAP_JSON', 'J_HOST_CAP_PATH', 'J_HOST_CAP_RANDOM', 'J_HOST_CAP_LOG',
        'J_JSON_MAX_INPUT_BYTES', 'J_JSON_MAX_OUTPUT_BYTES', 'J_JSON_MAX_DEPTH', 'J_JSON_MAX_INT_DIGITS', 'J_JSON_MAX_NUMBER_BYTES',
        'J_PROC_MAX_ARGS', 'J_PROC_MAX_ARGV_BYTES', 'J_PROC_MAX_ENV_BYTES', 'J_PROC_MAX_STDIN_BYTES', 'J_PROC_MAX_CAPTURE_BYTES', 'J_PROC_TIMEOUT_MAX_MS',
        'J_FS_WALK_MAX_ENTRIES', 'J_FS_WALK_MAX_DEPTH', 'J_LOG_MAX_LOGGERS')
    $badAdded = @($added | Where-Object { $l = $_; $m = ($allowed | Where-Object { $l -match ('#define\s+' + $_ + '\b') }); $m.Count -eq 0 })
    Report ($badAdded.Count -eq 0) ("public header additions are only the allowed caps/limits macros (" + $added.Count + " added lines)")
    Report ((@(& git diff -- runtime-native/include/jadeer_rt.h | Where-Object { $_ -match '^[+-]' -and $_ -notmatch '^(\+\+\+|---)' -and $_ -match 'JV_|OBJ_|JR_ERR_|JO_|JResult|JTag|JObjKind' })).Count -eq 0) 'no added/removed JTag/JObjKind/JOp/JResult/Host-class enum lines in jadeer_rt.h'
    $intH = [IO.File]::ReadAllText((Join-Path $repo 'runtime-native\src\runtime_internal.h'))
    Report ($intH -match '#define J_HOST_BUILTIN_COUNT 148u') 'J_HOST_BUILTIN_COUNT == 148u'
    Report ($intH -match 'J_HOST_CLASS_COUNT 9u') 'J_HOST_CLASS_COUNT == 9u'
    $pubH = [IO.File]::ReadAllText((Join-Path $repo 'runtime-native\include\jadeer_rt.h'))
    Report ($pubH -match '#define J_HOST_ABI_VERSION 1u') 'J_HOST_ABI_VERSION == 1u'

    # ---- tracked fixed point untouched, fixed_point True
    $h1 = (Get-FileHash (Join-Path $repo 'build\selfhost\stage1.jbc') -Algorithm SHA256).Hash.ToLower()
    $h2 = (Get-FileHash (Join-Path $repo 'build\selfhost\stage2.jbc') -Algorithm SHA256).Hash.ToLower()
    $h3 = (Get-FileHash (Join-Path $repo 'build\selfhost\stage3.jbc') -Algorithm SHA256).Hash.ToLower()
    $wantH = '225e678e81fe6ba4a57aad63a0a34aab6abde37e8ceb16062cb2a0e8c215e301'
    Report (($h1 -eq $wantH) -and ($h2 -eq $wantH) -and ($h3 -eq $wantH)) 'tracked stage1/2/3 SHA-256 == 225e...e301'
    Report ((& git diff --name-only -- build/selfhost) -join '' -eq '') 'git diff build/selfhost is empty'
    $fp = Get-Content (Join-Path $repo 'build\selfhost\fixpoint.txt') -Raw
    Report ($fp -match 'fixed_point:\s*True') 'fixpoint.txt says fixed_point: True'

    # ---- old artefacts not modified
    $d1 = @(& git diff --name-only -- docs)
    Report ($d1.Count -eq 0) 'tracked docs/ unchanged (no tracked docs modified by t2-t5)'
    $d2 = @(& git diff --name-only -- '*.jbc')
    Report ($d2.Count -eq 0) 'no tracked .jbc modified'
    $d3 = @(& git diff --name-only -- runtime/crates benchmark)
    Report ($d3.Count -eq 0) 'runtime/crates and benchmark unchanged'
    Report ((& git status --porcelain --untracked-files=no -- build/selfhost compiler/fixtures docs runtime/crates benchmark) -join '' -eq '') 'git status: no tracked change under build/selfhost, compiler/fixtures, docs, runtime/crates, benchmark'

    # ---- compiler/src does not import/use the new std libraries
    $imp = @(& git grep -n -E '^\s*from std\.(json|process|path|log|random)' -- compiler/src)
    Report ($imp.Count -eq 0) 'compiler/src contains no import of the new std modules'

    # ---- changed production files are exactly the expected batches' scope
    $changed = @(& git diff --name-only)
    $expected = @('compiler/src/bytecode/emitter.jde','compiler/src/hir/lower.jde','compiler/src/sema/sema.jde',
        'runtime-native/CMakeLists.txt','runtime-native/include/jadeer_rt.h','runtime-native/src/gc.c',
        'runtime-native/src/host_builtins.c','runtime-native/src/host_builtins.h','runtime-native/src/runtime_internal.h',
        'runtime-native/tests/host-builtins-independent/CMakeLists.txt','runtime-native/tests/host-builtins-independent/test_hbi_gc.c',
        'runtime-native/tests/independent/CMakeLists.txt','runtime-native/tests/independent/rnj_check.h',
        'runtime-native/tests/independent/test_rnj_gc.c','runtime-native/tests/independent/test_rnj_registry.c',
        'runtime-native/tests/jbc-tool-independent/CMakeLists.txt','runtime-native/tests/test_collection_methods.c',
        'runtime-native/tests/test_host_builtins.c','runtime-native/tests/test_signal.c',
        'runtime-native/tests/vm-runner-independent/CMakeLists.txt')
    $extra = @($changed | Where-Object { $expected -notcontains $_ })
    Report ($extra.Count -eq 0) ('tracked modifications are only the expected in-scope files (' + $changed.Count + ' files)')
    if ($extra.Count -gt 0) { Write-Host ('  unexpected: ' + ($extra -join ', ')) }
}
finally {
    Set-Location $orig
}
Write-Host ''
Write-Host ("STATIC_AUDIT PASS $($script:Pass) FAIL $($script:Fail)")
if ($script:Fail -eq 0) { exit 0 } else { exit 1 }
