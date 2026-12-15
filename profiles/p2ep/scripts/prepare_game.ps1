param(
    [string]$IsoPath = "",
    [string]$PspDecryptPath = "",
    [string]$PspSaves = "",
    [switch]$ExtractUsrdir
)

$ErrorActionPreference = "Stop"
$RepoRoot = Resolve-Path (Join-Path $PSScriptRoot "..\..\..")
$PrepScript = Join-Path $RepoRoot "profiles\p2_common\tools\prepare_p2_iso.py"

$pyArgs = @($PrepScript, "--profile", "p2ep")
if ($IsoPath) { $pyArgs += @("--iso", $IsoPath) }
if ($PspSaves) { $pyArgs += @("--psp-saves", $PspSaves) }
if ($PspDecryptPath) { $pyArgs += @("--pspdecrypt", $PspDecryptPath) }
if ($ExtractUsrdir) { $pyArgs += "--extract-usrdir" }

& python @pyArgs
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
