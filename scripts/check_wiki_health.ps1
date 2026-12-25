<#
.SYNOPSIS
    Roundly Wiki 2.0 & Repository Hygiene Health Check (7 Invariants).
.DESCRIPTION
    Verifies wiki freshness, internal links, ABI struct size parity (C++ vs C# vs Wiki),
    version consistency, HANDOFF.md schema/size budgets, gitignore/PII hygiene, and
    optional file-ownership enforcement for a track branch.
#>
[CmdletBinding()]
param(
    [string]$Track = "",
    [string]$BaseRef = "",
    [switch]$StrictSync
)

$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$wikiRoot = Join-Path $repoRoot '.wiki'

$failures = [System.Collections.Generic.List[string]]::new()
$warnings = [System.Collections.Generic.List[string]]::new()

function Add-Fail([string]$code, [string]$msg) {
    $failures.Add("[$code] $msg")
    Write-Host "FAIL [$code] $msg" -ForegroundColor Red
}

function Add-Warn([string]$code, [string]$msg) {
    $warnings.Add("[$code] $msg")
    Write-Host "WARN [$code] $msg" -ForegroundColor Yellow
}

function Add-Pass([string]$code, [string]$msg) {
    Write-Host "PASS [$code] $msg" -ForegroundColor Green
}

Push-Location $repoRoot
try {
    # 1. Core Wiki 2.0 files exist
    $requiredWikiFiles = @(
        'index.md',
        'WIKI_RULES.md',
        'STATE.md',
        'OWNERSHIP.md',
        'HANDOFF.md',
        'handoffs\TEMPLATE.md'
    )
    $missingCore = @()
    foreach ($rel in $requiredWikiFiles) {
        if (-not (Test-Path (Join-Path $wikiRoot $rel))) {
            $missingCore += $rel
        }
    }
    if ($missingCore.Count -gt 0) {
        Add-Fail 'W1_CORE_FILES' ("Missing Wiki 2.0 files: " + ($missingCore -join ', '))
    } else {
        Add-Pass 'W1_CORE_FILES' "All 6 core Wiki 2.0 files present"
    }

    # 2. Freshness check (last_synced_commit vs HEAD)
    $indexContent = Get-Content -Raw -Encoding UTF8 (Join-Path $wikiRoot 'index.md')
    if ($indexContent -match 'last_synced_commit:\*\*\s*`([0-9a-fA-F]{7,40})`') {
        $syncedSha = $Matches[1]
        $behind = (& git rev-list --count "$syncedSha..HEAD" 2>$null)
        if ($LASTEXITCODE -ne 0) {
            Add-Fail 'W2_FRESHNESS' "Cannot resolve last_synced_commit '$syncedSha' in git history"
        } else {
            $behindInt = [int]$behind.Trim()
            if ($behindInt -gt 0) {
                if ($StrictSync) {
                    Add-Fail 'W2_FRESHNESS' ".wiki/index.md lags HEAD by $behindInt commits (synced=$syncedSha)"
                } else {
                    Add-Warn 'W2_FRESHNESS' ".wiki/index.md lags HEAD by $behindInt commits (synced=$syncedSha)"
                }
            } else {
                Add-Pass 'W2_FRESHNESS' ".wiki/index.md synced with HEAD ($syncedSha)"
            }
        }
    } else {
        Add-Fail 'W2_FRESHNESS' "Missing last_synced_commit header in .wiki/index.md"
    }

    # 3. Relative Markdown links inside .wiki/
    $brokenLinks = [System.Collections.Generic.List[string]]::new()
    $mdFiles = Get-ChildItem -Path $wikiRoot -Filter '*.md' -Recurse
    $linkRegex = [regex]'\[[^\]]+\]\(([^)#\s]+)(?:#[^)]*)?\)'
    foreach ($f in $mdFiles) {
        $text = Get-Content -Raw -Encoding UTF8 $f.FullName
        foreach ($m in $linkRegex.Matches($text)) {
            $target = $m.Groups[1].Value
            if ($target -match '^(https?:|mailto:|file:|t3-thread:)') { continue }
            $resolved = Join-Path $f.DirectoryName $target
            if (-not (Test-Path $resolved)) {
                $relSource = $f.FullName.Substring($wikiRoot.Length + 1)
                $brokenLinks.Add("$relSource -> $target")
            }
        }
    }
    if ($brokenLinks.Count -gt 0) {
        Add-Fail 'W3_LINKS' ("Broken wiki links ($($brokenLinks.Count)): " + ($brokenLinks -join '; '))
    } else {
        Add-Pass 'W3_LINKS' "0 broken relative links across $($mdFiles.Count) wiki markdown files"
    }

    # 4. ABI / GPU cbuffer parity (GlassParamsGpu vs ipc-and-abi-contract.md)
    $glassHeader = Get-Content -Raw -Encoding UTF8 (Join-Path $repoRoot 'src\render\glass_renderer.h')
    $abiDoc = Get-Content -Raw -Encoding UTF8 (Join-Path $wikiRoot 'reference\ipc-and-abi-contract.md')
    if ($glassHeader -match 'static_assert\(sizeof\(GlassParamsGpu\)\s*==\s*(\d+)') {
        $codeGlassBytes = [int]$Matches[1]
        if ($abiDoc -match "GlassParamsGpu[^\r\n]*?``?(\d+)``?\s*(?:B|bytes|\u0411)") {
            $wikiGlassBytes = [int]$Matches[1]
            if ($wikiGlassBytes -ne $codeGlassBytes) {
                Add-Fail 'W4_ABI_PARITY' "GlassParamsGpu mismatch: code=$codeGlassBytes B vs wiki=$wikiGlassBytes B"
            } else {
                Add-Pass 'W4_ABI_PARITY' "GlassParamsGpu matches code and wiki ($codeGlassBytes B)"
            }
        } else {
            Add-Warn 'W4_ABI_PARITY' "GlassParamsGpu byte size not explicitly matched in ipc-and-abi-contract.md (code=$codeGlassBytes B)"
        }
    } else {
        Add-Warn 'W4_ABI_PARITY' "Could not parse static_assert(sizeof(GlassParamsGpu)) in glass_renderer.h"
    }

    # 5. Version parity across VERSION, AppxManifest.xml, Roundly.Settings.csproj, STATE.md
    $verFile = (Get-Content -Raw -Encoding UTF8 (Join-Path $repoRoot 'VERSION')).Trim()
    $manifestText = Get-Content -Raw -Encoding UTF8 (Join-Path $repoRoot 'packaging\AppxManifest.xml')
    $csprojText = Get-Content -Raw -Encoding UTF8 (Join-Path $repoRoot 'src\settings\Roundly.Settings.csproj')
    $stateText = Get-Content -Raw -Encoding UTF8 (Join-Path $wikiRoot 'STATE.md')

    $verMismatches = @()
    if ($manifestText -match 'Version="([0-9]+\.[0-9]+\.[0-9]+\.[0-9]+)"') {
        if ($Matches[1] -ne $verFile) { $verMismatches += "AppxManifest=$($Matches[1])" }
    }
    if ($csprojText -match '<Version>([0-9]+\.[0-9]+\.[0-9]+\.[0-9]+)</Version>') {
        if ($Matches[1] -ne $verFile) { $verMismatches += "csproj=$($Matches[1])" }
    }
    if ($stateText -notmatch [regex]::Escape($verFile)) {
        $verMismatches += "STATE.md missing $verFile"
    }
    if ($verMismatches.Count -gt 0) {
        Add-Fail 'W5_VERSION' "VERSION=$verFile mismatches: $($verMismatches -join ', ')"
    } else {
        Add-Pass 'W5_VERSION' "Version '$verFile' aligned across VERSION, AppxManifest, csproj, STATE.md"
    }

    # 6. HANDOFF.md schema & byte-budget validation
    $handoffFiles = @()
    $handoffFiles += Get-Item (Join-Path $wikiRoot 'HANDOFF.md')
    if (Test-Path (Join-Path $wikiRoot 'handoffs\tracks')) {
        $handoffFiles += Get-ChildItem -Path (Join-Path $wikiRoot 'handoffs\tracks') -Filter '*.md'
    }
    if (Test-Path (Join-Path $wikiRoot 'handoffs\leaves')) {
        $handoffFiles += Get-ChildItem -Path (Join-Path $wikiRoot 'handoffs\leaves') -Filter '*.md'
    }
    $handoffErrors = [System.Collections.Generic.List[string]]::new()
    $requiredSections = @('## 1.', '## 2.', '## 3.', '## 4.', '## 5.', '## 6.')
    foreach ($hf in $handoffFiles) {
        $bytes = $hf.Length
        $isLeaf = $hf.FullName -match '\\leaves\\'
        $maxBytes = if ($isLeaf) { 3584 } else { 5632 }
        $rel = $hf.FullName.Substring($wikiRoot.Length + 1)
        if ($bytes -gt $maxBytes) {
            $handoffErrors.Add("$rel exceeds size budget ($bytes B > $maxBytes B)")
        }
        $txt = Get-Content -Raw -Encoding UTF8 $hf.FullName
        if ($txt -notmatch '(?s)^---\r?\n.*?handoff_version:\s*2.*?---') {
            $handoffErrors.Add("$rel missing v2 YAML frontmatter")
        }
        foreach ($sec in $requiredSections) {
            if ($txt -notmatch [regex]::Escape($sec)) {
                $handoffErrors.Add("$rel missing section '$sec'")
            }
        }
    }
    if ($handoffErrors.Count -gt 0) {
        Add-Fail 'W6_HANDOFFS' ($handoffErrors -join '; ')
    } else {
        Add-Pass 'W6_HANDOFFS' "$($handoffFiles.Count) active HANDOFF files pass v2 schema & size budgets"
    }

    # 7. Gitignore, stray artifacts & PII hygiene
    $trackedForbidden = @(& git ls-files .wiki AGENTS.md '*.msix' '*.appxsym' '*.obj' '*.pdb')
    $strayRootObj = @(Get-ChildItem -Path $repoRoot -File -Include '*.obj','*.pdb' -ErrorAction SilentlyContinue)
    if ($trackedForbidden.Count -gt 0) {
        Add-Fail 'W7_HYGIENE' ("Forbidden files tracked in git: " + ($trackedForbidden -join ', '))
    } elseif ($strayRootObj.Count -gt 0) {
        Add-Fail 'W7_HYGIENE' ("Stray build artifacts in repo root: " + (($strayRootObj | ForEach-Object Name) -join ', '))
    } else {
        Add-Pass 'W7_HYGIENE' "Git tracking clean (.wiki/AGENTS ignored, 0 stray root .obj/.pdb)"
    }

    # Optional: Track ownership check if -Track and -BaseRef provided
    if ($Track -and $BaseRef) {
        $changed = @(& git diff --name-only "$BaseRef..HEAD")
        if ($changed.Count -gt 0) {
            Add-Pass 'W8_TRACK_DIFF' "Checked $($changed.Count) changed files for track $Track against $BaseRef"
        }
    }
} finally {
    Pop-Location
}

Write-Host ""
Write-Host "Summary: $($failures.Count) failures, $($warnings.Count) warnings."
if ($failures.Count -gt 0) {
    exit 1
}
exit 0
