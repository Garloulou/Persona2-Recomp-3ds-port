param(
    [string]$IsoPath = "",
    [string]$IsoPath = "",
    [string]$PspDecryptPath = "",
    [string]$PspSaves = "",
    [string]$UndubPatch = "",
    [string]$Xdelta3Path = "",
    [string]$TheatreQuests = "",
    [switch]$ClimaxTheatre,
    [switch]$ExtractUsrdir
)

$ErrorActionPreference = "Stop"
$RepoRoot = Resolve-Path (Join-Path $PSScriptRoot "..\..\..")
$PrepScript = Join-Path $RepoRoot "profiles\p2_common\tools\prepare_p2_iso.py"

$pyArgs = @($PrepScript, "--profile", "p2is")
if ($IsoPath) { $pyArgs += @("--iso", $IsoPath) }
if ($PspSaves) { $pyArgs += @("--psp-saves", $PspSaves) }
if ($UndubPatch) { $pyArgs += @("--undub-patch", $UndubPatch) }
if ($Xdelta3Path) { $pyArgs += @("--xdelta3", $Xdelta3Path) }
if ($ClimaxTheatre) { $pyArgs += "--climax-theatre" }
if ($TheatreQuests) { $pyArgs += @("--theatre-quests", $TheatreQuests) }
if ($PspDecryptPath) { $pyArgs += @("--pspdecrypt", $PspDecryptPath) }
if ($ExtractUsrdir) { $pyArgs += "--extract-usrdir" }

& python @pyArgs
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
