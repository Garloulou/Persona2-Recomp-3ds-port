param(
    [string]$Dump,
    [string]$Saves,
    [string]$Patches = "",
    [string]$PythonDecryptScript,
    [string]$PythonDecryptInterpreter,
    [string]$WorkRoot = (Join-Path $env:LOCALAPPDATA "Persona2Recompiler"),
    [switch]$BootstrapOnly,
    [switch]$ForcePortable,
    [switch]$LibraryOnly
)

$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$env:PYTHONUTF8 = "1"
$work = [IO.Path]::GetFullPath($WorkRoot)
$cache = Join-Path $work "Downloads"
$managed = Join-Path $work "Toolchain"
$manifest = Get-Content (Join-Path $PSScriptRoot "setup_sources.json") -Raw | ConvertFrom-Json
$tar = Join-Path $env:SystemRoot "System32/tar.exe"
$curl = Join-Path $env:SystemRoot "System32/curl.exe"

function Test-Asset([string]$Path, [string]$Digest) {
    return (Test-Path -LiteralPath $Path -PathType Leaf) -and
           ((Get-FileHash -LiteralPath $Path).Hash -eq $Digest)
}

function Get-Asset([string]$Key, [string]$FileName) {
    $asset = $manifest.$Key
    $file = Join-Path $cache $FileName
    if (Test-Asset $file $asset.sha256) { return $file }
    $partial = "$file.$PID.partial"
    try {
        Write-Host "Downloading $Key"
        & $curl --fail --silent --show-error --location --retry 2 --max-time 180 $asset.url --output $partial
        if ($LASTEXITCODE -ne 0 -or -not (Test-Asset $partial $asset.sha256)) {
            throw "Could not download and verify $Key."
        }
        Move-Item -LiteralPath $partial -Destination $file -Force
        return $file
    } finally {
        if (Test-Path -LiteralPath $partial) { Remove-Item -LiteralPath $partial }
    }
}

function Expand-Tool([string]$Key, [string]$FileName, [string]$Destination, [string]$Executable) {
    if (Test-Path -LiteralPath $Executable -PathType Leaf) { return }
    $archive = Get-Asset $Key $FileName
    $tmpDest = "$Destination.$PID.tmp"
    if (Test-Path -LiteralPath $tmpDest) { Remove-Item -LiteralPath $tmpDest -Recurse -Force }
    if (Test-Path -LiteralPath $Destination) { Remove-Item -LiteralPath $Destination -Recurse -Force }
    New-Item -ItemType Directory -Force $tmpDest | Out-Null
    try {
        if ($FileName.EndsWith(".zip", [StringComparison]::OrdinalIgnoreCase)) {
            Add-Type -AssemblyName System.IO.Compression.FileSystem
            [IO.Compression.ZipFile]::ExtractToDirectory($archive, $tmpDest)
        } else {
            & $tar -xf $archive -C $tmpDest
            if ($LASTEXITCODE -ne 0) { throw "Unable to unpack $Key." }
        }
        New-Item -ItemType Directory -Force (Split-Path $Destination -Parent) | Out-Null
        Move-Item -LiteralPath $tmpDest -Destination $Destination -Force
    } finally {
        if (Test-Path -LiteralPath $tmpDest) { Remove-Item -LiteralPath $tmpDest -Recurse -Force -ErrorAction SilentlyContinue }
    }
    if (-not (Test-Path -LiteralPath $Executable -PathType Leaf)) {
        throw "Unable to unpack $Key."
    }
}

$script:TarHasZstd = ((& $tar --version 2>$null) -join "`n") -match 'libzstd'
$script:ZstdExe = ""

function Get-ZstdExe {
    if ($script:ZstdExe -and (Test-Path -LiteralPath $script:ZstdExe -PathType Leaf)) {
        return $script:ZstdExe
    }
    $exe = Join-Path $managed "zstd/zstd-v1.5.7-win64/zstd.exe"
    Expand-Tool "zstd" "zstd-v1.5.7-win64.zip" (Join-Path $managed "zstd") $exe
    $script:ZstdExe = $exe
    return $exe
}

function Unpack-ZstPackage([string]$ArchivePath, [string]$StagingDir, [string]$Label) {
    $tarArgs = @("-C", $StagingDir, "--exclude", ".BUILDINFO", "--exclude", ".MTREE", "--exclude", ".PKGINFO", "--exclude", ".INSTALL")
    if ($script:TarHasZstd) {
        & $tar -xf $ArchivePath @tarArgs
        if ($LASTEXITCODE -eq 0) { return }
        # Fall back to standalone zstd.exe if Windows bsdtar fails on this archive.
        $script:TarHasZstd = $false
    }
    $zstd = Get-ZstdExe
    $rawTar = "$ArchivePath.$PID.tar"
    try {
        & $zstd -d -q -f $ArchivePath -o $rawTar
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $rawTar -PathType Leaf)) {
            throw "Unable to unpack $Label."
        }
        & $tar -xf $rawTar @tarArgs
        if ($LASTEXITCODE -ne 0) {
            throw "Unable to unpack $Label."
        }
    } finally {
        if (Test-Path -LiteralPath $rawTar) { Remove-Item -LiteralPath $rawTar -Force -ErrorAction SilentlyContinue }
    }
}

function Command-Path([string]$Command) {
    $item = Get-Command $Command -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($item) { return $item.Source }
    return ""
}

function Has-Compiler([string]$Prefix) {
    return (Test-Path "$Prefix/bin/g++.exe") -and (Test-Path "$Prefix/bin/gcc.exe") -and
           (Test-Path "$Prefix/bin/glslangValidator.exe") -and (Test-Path "$Prefix/bin/spirv-cross.exe") -and
           (Test-Path "$Prefix/lib/libavcodec.dll.a") -and (Test-Path "$Prefix/bin/python.exe")
}

function Ensure-CaBundle([string]$Prefix) {
    $candidates = @($env:SSL_CERT_FILE, "$Prefix/etc/ssl/cert.pem", "$Prefix/etc/ssl/certs/ca-bundle.crt")
    foreach ($candidate in $candidates) {
        if ($candidate -and (Test-Path -LiteralPath $candidate -PathType Leaf) -and ((Get-Item -LiteralPath $candidate).Length -gt 0)) {
            $env:SSL_CERT_FILE = $candidate
            return
        }
    }
    $certDir = Join-Path $managed "certs"
    New-Item -ItemType Directory -Force $certDir | Out-Null
    $bundle = Join-Path $certDir "windows-ca-bundle.pem"
    $tmp = "$bundle.$PID.tmp"
    $now = [DateTime]::UtcNow
    $sb = [Text.StringBuilder]::new()
    foreach ($location in @("LocalMachine", "CurrentUser")) {
        $store = [Security.Cryptography.X509Certificates.X509Store]::new("Root", $location)
        $store.Open([Security.Cryptography.X509Certificates.OpenFlags]::ReadOnly)
        try {
            foreach ($cert in $store.Certificates) {
                if ($cert.NotAfter.ToUniversalTime() -gt $now) {
                    [void]$sb.AppendLine("-----BEGIN CERTIFICATE-----")
                    [void]$sb.AppendLine([Convert]::ToBase64String($cert.RawData, [Base64FormattingOptions]::InsertLineBreaks))
                    [void]$sb.AppendLine("-----END CERTIFICATE-----")
                }
            }
        } finally {
            $store.Close()
        }
    }
    try {
        [IO.File]::WriteAllText($tmp, $sb.ToString(), [Text.UTF8Encoding]::new($false))
        Move-Item -LiteralPath $tmp -Destination $bundle -Force
    } finally {
        if (Test-Path -LiteralPath $tmp) { Remove-Item -LiteralPath $tmp -Force -ErrorAction SilentlyContinue }
    }
    $env:SSL_CERT_FILE = $bundle
}

function Install-Portables([string]$Directory) {
    $lockFile = Join-Path $PSScriptRoot "setup_ucrt_packages.json"
    $packages = ConvertFrom-Json (Get-Content -LiteralPath $lockFile -Raw)
    $revision = (Get-FileHash -LiteralPath $lockFile).Hash.Substring(0, 16).ToLowerInvariant()
    $destination = Join-Path $Directory $revision
    $prefix = Join-Path $destination "ucrt64"
    if ((Has-Compiler $prefix) -and (Test-Path "$prefix/bin/cmake.exe") -and
        (Test-Path "$prefix/bin/ninja.exe") -and (Test-Path "$prefix/lib/cmake/SDL3/SDL3Config.cmake")) {
        return $prefix
    }

    Write-Host "##step|9|Downloading the verified Windows compiler and libraries"
    $downloads = Join-Path $cache "ucrt64"
    New-Item -ItemType Directory -Force $downloads | Out-Null
    $pending = @()
    foreach ($package in $packages) {
        if ($package.file -notmatch '^mingw-w64-ucrt-x86_64-[a-zA-Z0-9.+_~-]+\.pkg\.tar\.zst$') {
            throw "Invalid filename in the Windows toolchain manifest."
        }
        if (-not (Test-Asset (Join-Path $downloads $package.file) $package.sha256)) { $pending += $package }
    }
    if ($pending.Count) {
        $config = Join-Path $downloads "curl-$PID.txt"
        $lines = foreach ($package in $pending) {
            'url = "https://repo.msys2.org/mingw/ucrt64/' + $package.file + '"'
            'output = "' + $package.file + '.partial"'
        }
        Set-Content -LiteralPath $config -Value $lines -Encoding Ascii
        Push-Location -LiteralPath $downloads
        try {
            & $curl --parallel --parallel-max 8 --fail --silent --show-error --location --retry 2 --max-time 180 --config $config
            foreach ($package in $pending) {
                $partial = $package.file + ".partial"
                if (-not (Test-Asset $partial $package.sha256)) {
                    $mirror = "https://mirror.msys2.org/mingw/ucrt64/" + $package.file
                    & $curl --fail --silent --show-error --location --retry 2 --max-time 120 $mirror --output $partial
                }
                if (-not (Test-Asset $partial $package.sha256)) {
                    throw "Could not download and verify $($package.file)."
                }
                Move-Item -LiteralPath $partial -Destination $package.file -Force
            }
        } finally {
            Pop-Location
            Remove-Item -LiteralPath $config
        }
    }

    Write-Host "##step|13|Unpacking the Windows compiler and libraries"
    $staging = "$destination.staging"
    if (Test-Path -LiteralPath $staging) { Remove-Item -LiteralPath $staging -Recurse -Force }
    New-Item -ItemType Directory -Force $staging | Out-Null
    try {
        foreach ($package in $packages) {
            Unpack-ZstPackage (Join-Path $downloads $package.file) $staging $package.file
        }
        $candidate = Join-Path $staging "ucrt64"
        if (-not (Has-Compiler $candidate) -or -not (Test-Path "$candidate/lib/cmake/SDL3/SDL3Config.cmake")) {
            throw "The portable setup is missing a compiler or SDL3."
        }
        Move-Item -LiteralPath $staging -Destination $destination
    } finally {
        if (Test-Path -LiteralPath $staging) {
            Remove-Item -LiteralPath $staging -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
    return $prefix
}

function Resolve-WindowsToolchain {
    Write-Output "##step|5|Preparing Windows build tools"
    $ucrt = ""
    $cmake = ""
    $ninja = ""
    $sdl = ""
    if (-not $ForcePortable) {
        $msysCandidates = @(
            "C:\msys64\ucrt64",
            (Join-Path $PSScriptRoot "../../../msys64/ucrt64"),
            (Join-Path $PSScriptRoot "../../../../msys64/ucrt64")
        )
        $global = $msysCandidates | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
        if (-not $global) { $global = "C:\msys64\ucrt64" }
        $localCmake = Command-Path "cmake.exe"
        $localNinja = Command-Path "ninja.exe"
        $sdlCandidates = @("$global/lib/cmake/SDL3", "$global/cmake")
        $sdkRoot = Join-Path $env:USERPROFILE "Projects\deps"
        if (Test-Path -LiteralPath $sdkRoot) {
            $sdlCandidates += Get-ChildItem -LiteralPath $sdkRoot -Directory -Filter "SDL3-*" |
                Sort-Object Name -Descending | ForEach-Object { Join-Path $_.FullName "cmake" }
        }
        $localSdl = $sdlCandidates | Where-Object { Test-Path "$_/SDL3Config.cmake" } | Select-Object -First 1
        $hasCrypto = Test-Path "$global/lib/python*/site-packages/Crypto/Cipher/AES.py"
        if ((Has-Compiler $global) -and $localCmake -and $localNinja -and $localSdl -and
            ((($Patches -split ",") -notcontains "ep-hd") -or $hasCrypto)) {
            $ucrt = $global
            $cmake = $localCmake
            $ninja = $localNinja
            $sdl = $localSdl
        }
    }
    if (-not $ucrt) {
        $ucrt = Install-Portables $managed
        $cmake = "$ucrt/bin/cmake.exe"
        $ninja = "$ucrt/bin/ninja.exe"
        $sdl = "$ucrt/lib/cmake/SDL3"
    }

    $env:Path = "$ucrt\bin;" + $env:Path
    Ensure-CaBundle $ucrt
    $psp = Join-Path $managed "pspdecrypt/pspdecrypt.exe"
    $dxc = Join-Path $managed "dxc/bin/x64/dxc.exe"
    if ($PythonDecryptScript) {
        if (-not $PythonDecryptInterpreter) { throw "Select a Python interpreter for the local decryptor." }
        $decrypt = @("--python-decrypt-script", $PythonDecryptScript, "--python-decrypt-interpreter", $PythonDecryptInterpreter)
    } else {
        Expand-Tool "pspdecrypt" "pspdecrypt.zip" (Split-Path $psp) $psp
        $decrypt = @("--pspdecrypt", $psp)
    }
    Expand-Tool "dxc" "dxc.zip" (Join-Path $managed "dxc") $dxc
    $delta = ""
    $selectedPatches = $Patches -split ","
    if ($selectedPatches -contains "undub" -or $selectedPatches -contains "french") {
        $delta = Join-Path $managed "xdelta/xdelta3-3.2.2-windows-x86_64/xdelta3.exe"
        Expand-Tool "xdelta" "xdelta.zip" (Join-Path $managed "xdelta") $delta
    }
    return [pscustomobject]@{
        Ucrt = $ucrt
        Cmake = $cmake
        Ninja = $ninja
        Sdl = $sdl
        Dxc = $dxc
        DecryptArgs = $decrypt
        Xdelta = $delta
    }
}

function Invoke-Setup {
    $tc = Resolve-WindowsToolchain
    if ($BootstrapOnly) {
        Write-Output "Tools ready under $($tc.Ucrt)"
        return
    }
    if (-not $Dump) { throw "Select a PSP ISO to build." }
    $arguments = @(
        (Join-Path $PSScriptRoot "setup_build.py"), "--dump", $Dump, "--work", $work, "--cmake", $tc.Cmake,
        "--ninja", $tc.Ninja, "--ucrt", $tc.Ucrt, "--sdl", $tc.Sdl, "--dxc", $tc.Dxc
    )
    $arguments += $tc.DecryptArgs
    if ($Saves) { $arguments += @("--saves", $Saves) }
    if ($Patches) { $arguments += @("--patches", $Patches) }
    if ($tc.Xdelta) { $arguments += @("--xdelta", $tc.Xdelta) }
    & "$($tc.Ucrt)/bin/python.exe" @arguments
    exit $LASTEXITCODE
}

if (-not $LibraryOnly) {
    New-Item -ItemType Directory -Force $cache, $managed | Out-Null
    try {
        $setupLock = [IO.File]::Open((Join-Path $work ".setup.lock"), "OpenOrCreate", "ReadWrite", "None")
    } catch [IO.IOException] {
        throw "A Persona 2 build is already using this build folder."
    }
    try { Invoke-Setup } finally { $setupLock.Dispose() }
}
