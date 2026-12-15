param(
    [string]$Dump,
    [string]$Saves,
    [string]$Patches = "",
    [string]$Sdk,
    [string]$JavaHome,
    [string]$FfmpegSdk,
    [string]$PythonDecryptScript,
    [string]$PythonDecryptInterpreter,
    [string]$Optimization = "2",
    [switch]$Install,
    [string]$Serial,
    [switch]$DeployOnly,
    [string]$WorkRoot = (Join-Path $env:LOCALAPPDATA "Persona2Recompiler"),
    [switch]$BootstrapOnly,
    [switch]$ForcePortable
)

$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$env:PYTHONUTF8 = "1"

$repoTools = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot "../../tools"))
$androidManifest = Get-Content (Join-Path $PSScriptRoot "android_sources.json") -Raw | ConvertFrom-Json
$work = [IO.Path]::GetFullPath($WorkRoot)
$cache = Join-Path $work "Downloads"
$managed = Join-Path $work "Toolchain"

# Reuse Windows UCRT64, zstd fallback, pspdecrypt/xdelta/CA bundle helpers from setup_bootstrap.ps1.
. (Join-Path $repoTools "setup_bootstrap.ps1") -WorkRoot $work -Patches $Patches `
    -PythonDecryptScript $PythonDecryptScript -PythonDecryptInterpreter $PythonDecryptInterpreter `
    -ForcePortable:$ForcePortable -LibraryOnly

function Get-AndroidAsset([string]$Url, [string]$Sha256, [string]$FileName, [string]$Label) {
    $file = Join-Path $cache $FileName
    if (Test-Asset $file $Sha256) { return $file }
    $partial = "$file.$PID.partial"
    try {
        Write-Host "Downloading $Label"
        & $curl --fail --silent --show-error --location --retry 2 --max-time 300 $Url --output $partial
        if ($LASTEXITCODE -ne 0 -or -not (Test-Asset $partial $Sha256)) {
            throw "Could not download and verify $Label."
        }
        Move-Item -LiteralPath $partial -Destination $file -Force
        return $file
    } finally {
        if (Test-Path -LiteralPath $partial) { Remove-Item -LiteralPath $partial -Force -ErrorAction SilentlyContinue }
    }
}

function Find-JavaHome([string]$Explicit) {
    $candidates = @()
    if ($Explicit) { $candidates += $Explicit }
    if ($env:JAVA_HOME) { $candidates += $env:JAVA_HOME }
    $javac = Command-Path "javac.exe"
    if ($javac) { $candidates += (Split-Path (Split-Path $javac -Parent) -Parent) }
    $managedJdk = Join-Path $managed "jdk"
    if (Test-Path -LiteralPath $managedJdk) {
        if (Test-Path (Join-Path $managedJdk "bin/javac.exe")) { $candidates += $managedJdk }
        Get-ChildItem -LiteralPath $managedJdk -Directory -ErrorAction SilentlyContinue | ForEach-Object { $candidates += $_.FullName }
    }
    foreach ($root in @(
        (Join-Path $env:USERPROFILE "scoop/apps/openjdk/current"),
        "C:\Program Files\Microsoft",
        "C:\Program Files\Eclipse Adoptium",
        "C:\Program Files\Java"
    )) {
        if (Test-Path -LiteralPath $root) {
            if (Test-Path (Join-Path $root "bin/javac.exe")) { $candidates += $root }
            Get-ChildItem -LiteralPath $root -Directory -ErrorAction SilentlyContinue |
                Sort-Object Name -Descending | ForEach-Object { $candidates += $_.FullName }
        }
    }
    foreach ($dir in $candidates) {
        if ($dir -and (Test-Path -LiteralPath (Join-Path $dir "bin/javac.exe") -PathType Leaf)) {
            return ([IO.Path]::GetFullPath($dir))
        }
    }
    return ""
}

function Ensure-Jdk {
    $found = Find-JavaHome $JavaHome
    if ($found) { return $found }
    Write-Host "##step|8|Downloading Microsoft OpenJDK 21 for Android APK packaging"
    $dest = Join-Path $managed "jdk"
    $archive = Get-AndroidAsset $androidManifest.jdk.url $androidManifest.jdk.sha256 "microsoft-jdk-21.0.7-windows-x64.zip" "Microsoft OpenJDK 21"
    $tmp = "$dest.$PID.tmp"
    if (Test-Path -LiteralPath $tmp) { Remove-Item -LiteralPath $tmp -Recurse -Force }
    if (Test-Path -LiteralPath $dest) { Remove-Item -LiteralPath $dest -Recurse -Force }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    New-Item -ItemType Directory -Force $tmp | Out-Null
    try {
        [IO.Compression.ZipFile]::ExtractToDirectory($archive, $tmp)
        Move-Item -LiteralPath $tmp -Destination $dest -Force
    } finally {
        if (Test-Path -LiteralPath $tmp) { Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue }
    }
    $resolved = Find-JavaHome ""
    if (-not $resolved) { throw "Failed to prepare JDK 21." }
    return $resolved
}

function Find-AndroidSdk([string]$Explicit) {
    $candidates = @()
    if ($Explicit) { $candidates += $Explicit }
    if ($env:ANDROID_HOME) { $candidates += $env:ANDROID_HOME }
    if ($env:ANDROID_SDK_ROOT) { $candidates += $env:ANDROID_SDK_ROOT }
    $candidates += @(
        (Join-Path $managed "android-sdk"),
        (Join-Path $env:USERPROFILE "scoop/apps/android-clt/current"),
        (Join-Path $env:LOCALAPPDATA "Android/Sdk")
    )
    foreach ($dir in $candidates) {
        if ($dir -and (Test-Path -LiteralPath (Join-Path $dir "ndk") -PathType Container)) {
            $hasNdk = @(Get-ChildItem -LiteralPath (Join-Path $dir "ndk") -Directory -ErrorAction SilentlyContinue |
                Where-Object { Test-Path (Join-Path $_.FullName "build/cmake/android.toolchain.cmake") }).Count -gt 0
            $hasTools = @(Get-ChildItem -LiteralPath (Join-Path $dir "build-tools") -Directory -ErrorAction SilentlyContinue |
                Where-Object { Test-Path (Join-Path $_.FullName "apksigner.bat") }).Count -gt 0
            $hasPlat = @(Get-ChildItem -LiteralPath (Join-Path $dir "platforms") -Directory -ErrorAction SilentlyContinue |
                Where-Object { Test-Path (Join-Path $_.FullName "android.jar") }).Count -gt 0
            if ($hasNdk -and $hasTools -and $hasPlat) {
                return ([IO.Path]::GetFullPath($dir))
            }
        }
    }
    return ""
}

function Ensure-AndroidSdk([string]$JdkHome) {
    $found = Find-AndroidSdk $Sdk
    if ($found) { return $found }
    Write-Host "##step|11|Installing Android SDK 35 and NDK 28"
    $sdkRoot = Join-Path $managed "android-sdk"
    $cltDir = Join-Path $sdkRoot "cmdline-tools/latest"
    $sdkManager = Join-Path $cltDir "bin/sdkmanager.bat"
    if (-not (Test-Path -LiteralPath $sdkManager -PathType Leaf)) {
        $zip = Get-AndroidAsset $androidManifest.commandlinetools.url $androidManifest.commandlinetools.sha256 `
            "commandlinetools-win-13114758_latest.zip" "Android SDK command-line tools"
        $tmp = "$cltDir.$PID.tmp"
        if (Test-Path -LiteralPath $tmp) { Remove-Item -LiteralPath $tmp -Recurse -Force }
        New-Item -ItemType Directory -Force $tmp | Out-Null
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        try {
            [IO.Compression.ZipFile]::ExtractToDirectory($zip, $tmp)
            $inner = Join-Path $tmp "cmdline-tools"
            if (-not (Test-Path -LiteralPath (Join-Path $inner "bin/sdkmanager.bat"))) {
                throw "Unexpected Android command-line tools layout."
            }
            New-Item -ItemType Directory -Force (Split-Path $cltDir -Parent) | Out-Null
            if (Test-Path -LiteralPath $cltDir) { Remove-Item -LiteralPath $cltDir -Recurse -Force }
            Move-Item -LiteralPath $inner -Destination $cltDir -Force
        } finally {
            if (Test-Path -LiteralPath $tmp) { Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue }
        }
    }
    $env:JAVA_HOME = $JdkHome
    $env:ANDROID_HOME = $sdkRoot
    $env:ANDROID_SDK_ROOT = $sdkRoot
    $yes = ("y`r`n" * 16)
    $yes | & $sdkManager "--sdk_root=$sdkRoot" "--licenses" | Out-Null
    & $sdkManager "--sdk_root=$sdkRoot" "platform-tools" "platforms;android-35" "build-tools;35.0.1" "ndk;28.2.13676358"
    if ($LASTEXITCODE -ne 0) { throw "sdkmanager failed while installing Android SDK/NDK components." }
    $resolved = Find-AndroidSdk $sdkRoot
    if (-not $resolved) { throw "Android SDK installation under $sdkRoot is incomplete." }
    return $resolved
}

function Ensure-MsysPosix([string]$UcrtRoot) {
    $parentUsr = Join-Path (Split-Path $UcrtRoot -Parent) "usr/bin"
    foreach ($candidate in @($parentUsr, "C:\msys64\usr\bin", (Join-Path $managed "msys-posix/usr/bin"))) {
        if ((Test-Path -LiteralPath (Join-Path $candidate "bash.exe") -PathType Leaf) -and
            (Test-Path -LiteralPath (Join-Path $candidate "make.exe") -PathType Leaf)) {
            return ([IO.Path]::GetFullPath($candidate))
        }
    }
    Write-Host "##step|15|Preparing minimal POSIX build shell for Android FFmpeg decoders"
    $downloads = Join-Path $cache "msys-posix"
    $dest = Join-Path $managed "msys-posix"
    $staging = "$dest.$PID.staging"
    New-Item -ItemType Directory -Force $downloads | Out-Null
    $packages = $androidManifest.msys_packages
    foreach ($pkg in $packages) {
        $file = Join-Path $downloads $pkg.file
        if (Test-Asset $file $pkg.sha256) { continue }
        $partial = "$file.$PID.partial"
        try {
            & $curl --fail --silent --show-error --location --retry 2 --max-time 180 `
                ("https://repo.msys2.org/msys/x86_64/" + $pkg.file) --output $partial
            if (-not (Test-Asset $partial $pkg.sha256)) {
                & $curl --fail --silent --show-error --location --retry 2 --max-time 180 `
                    ("https://mirror.msys2.org/msys/x86_64/" + $pkg.file) --output $partial
            }
            if (-not (Test-Asset $partial $pkg.sha256)) { throw "Could not download $($pkg.file)." }
            Move-Item -LiteralPath $partial -Destination $file -Force
        } finally {
            if (Test-Path -LiteralPath $partial) { Remove-Item -LiteralPath $partial -Force -ErrorAction SilentlyContinue }
        }
    }
    if (Test-Path -LiteralPath $staging) { Remove-Item -LiteralPath $staging -Recurse -Force }
    if (Test-Path -LiteralPath $dest) { Remove-Item -LiteralPath $dest -Recurse -Force }
    New-Item -ItemType Directory -Force $staging | Out-Null
    try {
        foreach ($pkg in $packages) {
            Unpack-ZstPackage (Join-Path $downloads $pkg.file) $staging $pkg.file
        }
        Move-Item -LiteralPath $staging -Destination $dest -Force
    } finally {
        if (Test-Path -LiteralPath $staging) { Remove-Item -LiteralPath $staging -Recurse -Force -ErrorAction SilentlyContinue }
    }
    $usr = Join-Path $dest "usr/bin"
    if (-not (Test-Path (Join-Path $usr "make.exe"))) { throw "Portable MSYS POSIX installation failed." }
    return $usr
}

function Invoke-AndroidSetup {
    $tc = Resolve-WindowsToolchain
    if ($DeployOnly) {
        $resolvedSdk = Find-AndroidSdk $Sdk
        if (-not $resolvedSdk) { throw "Android SDK not found for ADB deployment." }
        & "$($tc.Ucrt)/bin/python.exe" (Join-Path $PSScriptRoot "build_android.py") --work $work --sdk $resolvedSdk --deploy-only @(if ($Serial) { "--serial", $Serial })
        exit $LASTEXITCODE
    }

    $jdkHome = Ensure-Jdk
    $sdkRoot = Ensure-AndroidSdk $jdkHome
    $msysUsr = ""
    if (-not $FfmpegSdk) {
        $msysUsr = Ensure-MsysPosix $tc.Ucrt
    }
    if ($BootstrapOnly) {
        Write-Output "Android tools ready: SDK=$sdkRoot JDK=$jdkHome UCRT=$($tc.Ucrt)"
        return
    }
    if (-not $Dump) { throw "Select a PSP ISO to build." }

    $argsList = @(
        (Join-Path $PSScriptRoot "build_android.py"),
        "--dump", $Dump,
        "--work", $work,
        "--ucrt", $tc.Ucrt,
        "--cmake", $tc.Cmake,
        "--ninja", $tc.Ninja,
        "--sdk", $sdkRoot,
        "--java-home", $jdkHome,
        "--optimization", $Optimization
    )
    $argsList += $tc.DecryptArgs
    if ($FfmpegSdk) { $argsList += @("--ffmpeg-sdk", $FfmpegSdk) }
    if ($msysUsr) { $argsList += @("--msys-usr", $msysUsr) }
    if ($Saves) { $argsList += @("--saves", $Saves) }
    if ($Patches) { $argsList += @("--patches", $Patches) }
    if ($tc.Xdelta) { $argsList += @("--xdelta", $tc.Xdelta) }
    if ($Install) { $argsList += "--install" }
    if ($Serial) { $argsList += @("--serial", $Serial) }

    & "$($tc.Ucrt)/bin/python.exe" @argsList
    exit $LASTEXITCODE
}

New-Item -ItemType Directory -Force $cache, $managed | Out-Null
try {
    $setupLock = [IO.File]::Open((Join-Path $work ".setup.lock"), "OpenOrCreate", "ReadWrite", "None")
} catch [IO.IOException] {
    throw "A Persona 2 build is already using this build folder."
}
try { Invoke-AndroidSetup } finally { $setupLock.Dispose() }
