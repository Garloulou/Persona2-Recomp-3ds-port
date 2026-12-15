param(
    [string]$BuildDir = ""
)

$ErrorActionPreference = "Stop"
$ProfileDir = Resolve-Path (Join-Path $PSScriptRoot "..")
$RepoRoot = Resolve-Path (Join-Path $ProfileDir "..\..")
if (-not $BuildDir) { $BuildDir = Join-Path $RepoRoot "out\p2is" }

$Elf = Join-Path $ProfileDir "game\EBOOT.ELF"
if (-not (Test-Path $Elf)) {
    throw "Missing $Elf — run profiles/p2is/scripts/prepare_game.ps1 -IsoPath <your_p2is.iso> first."
}

cmake --build $BuildDir --target psp_analyze psp_recomp
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$AnalysisDir = Join-Path $ProfileDir "analysis"
$GeneratedDir = Join-Path $ProfileDir "generated"
New-Item -ItemType Directory -Force -Path $AnalysisDir, $GeneratedDir | Out-Null
Remove-Item -LiteralPath (Join-Path $GeneratedDir "launcher-build-inputs.txt") -ErrorAction SilentlyContinue

$Analyzer = Join-Path $BuildDir "psp_analyze.exe"
$Recomp = Join-Path $BuildDir "psp_recomp.exe"

& $Analyzer $Elf (Join-Path $AnalysisDir "report.json")
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

& $Recomp $Elf --auto $GeneratedDir
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "AOT generation complete. Reconfigure and build Yakumo with:"
Write-Host "  cmake -S `"$RepoRoot`" -B `"$BuildDir`""
Write-Host "  cmake --build `"$BuildDir`" --target Yakumo"
