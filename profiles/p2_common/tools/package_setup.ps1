param(
    [Parameter(Mandatory = $true)][string]$InspectorBuild,
    [string]$Output = "out/releases/Persona2-PSP-Recompiler-v1.2-win64.zip"
)

$ErrorActionPreference = "Stop"
$root = (Resolve-Path (Join-Path $PSScriptRoot "../../..")).Path
$archive = [IO.Path]::GetFullPath($Output)
$destination = Split-Path $archive -Parent
New-Item -ItemType Directory -Force $destination | Out-Null
$stage = Join-Path $destination ("setup-" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force $stage | Out-Null
try {
    $inspector = (Resolve-Path (Join-Path $InspectorBuild "bin/Persona2Recompiler.exe")).Path
    Copy-Item -LiteralPath $inspector -Destination (Join-Path $stage "DiscInspector.exe")
    $compiler = Join-Path $env:SystemRoot "Microsoft.NET/Framework64/v4.0.30319/csc.exe"
    $launcher = Join-Path $stage "Persona2Recompiler.exe"
    $code = Join-Path $PSScriptRoot "SetupLauncher.cs"
    & $compiler /nologo /target:winexe /platform:x64 /optimize+ /reference:System.Windows.Forms.dll /reference:System.Drawing.dll "/out:$launcher" $code
    if ($LASTEXITCODE -ne 0) { throw "The Windows setup launcher failed to compile." }

    $tracked = Join-Path $stage "tracked.zip"
    & git -C $root archive --prefix=source/ --format=zip -o $tracked HEAD -- . ':(exclude)site/assets/alpha-video.mp4'
    if ($LASTEXITCODE -ne 0) { throw "Git could not create the source snapshot." }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::ExtractToDirectory($tracked, $stage)
    Remove-Item -LiteralPath $tracked
    $source = Join-Path $stage "source"
    Copy-Item -LiteralPath (Join-Path $source "profiles/p2_common/WINDOWS_SETUP.md") -Destination (Join-Path $stage "Start here.md")
    $forbidden = Get-ChildItem -LiteralPath $source -Recurse -Force -File | Where-Object {
        $_.Extension -in @(".iso", ".cso", ".elf", ".edat", ".sav", ".pbp", ".prx", ".mp4") -or
        $_.Name -match '^(DATA\.BIN|EBOOT\.BIN|generated_registry\.cpp|generated_unit_.*\.cpp)$'
    } | Select-Object -First 1
    if ($forbidden) { throw "Unexpected game data in release stage: $($forbidden.Name)" }
    $verification = Start-Process -FilePath $launcher -ArgumentList "--check" -PassThru -Wait -WindowStyle Hidden
    if ($verification.ExitCode -ne 0) { throw "The setup package failed its content check." }

    # ZIP entries store local time without a time zone. Date every file two days back so that
    # users in time zones behind the packager never extract sources dated in the future, which
    # makes Ninja re-run CMake until it fails with "build.ninja still dirty after 100 tries".
    $stamp = (Get-Date).AddDays(-2)
    Get-ChildItem -LiteralPath $stage -Recurse -Force | ForEach-Object { $_.LastWriteTime = $stamp }

    $pending = "$archive.partial"
    try {
        [IO.Compression.ZipFile]::CreateFromDirectory($stage, $pending)
        Move-Item -LiteralPath $pending -Destination $archive -Force
    } finally {
        if (Test-Path -LiteralPath $pending) { Remove-Item -LiteralPath $pending }
    }
    $digest = (Get-FileHash -LiteralPath $archive).Hash.ToLowerInvariant()
    Set-Content -LiteralPath "$archive.sha256" -Encoding Ascii -Value "$digest  $([IO.Path]::GetFileName($archive))"
    Write-Output $archive
} finally {
    $resolvedStage = (Resolve-Path -LiteralPath $stage).Path
    if ((Split-Path $resolvedStage -Parent) -eq $destination -and (Split-Path $resolvedStage -Leaf) -match '^setup-[a-f0-9]{32}$') {
        Remove-Item -LiteralPath $resolvedStage -Recurse -Force
    }
}
