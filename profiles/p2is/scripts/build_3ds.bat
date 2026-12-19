@echo off
rem Builds the Nintendo 3DS homebrew (out\3ds-p2is\bin\p2is.3dsx) on Windows.
rem
rem Usage: profiles\p2is\scripts\build_3ds.bat [reconfigure] [extra CMake -D options...]
rem   reconfigure  run the CMake configure step even if the build directory exists
rem
rem Environment:
rem   DEVKITPRO   devkitPro install (default C:\devkitPro)
rem   JOBS        parallel compile jobs (default 2; generated units need a lot of RAM)
rem
rem Requires devkitPro with the 3ds-dev group plus cmake, ninja and python in its MSYS2:
rem   C:\devkitPro\msys2\usr\bin\bash.exe -lc "pacman -S --needed 3ds-dev cmake ninja python"
rem and generated AOT units in profiles\p2is\generated (see profiles\p2is\README.md).

setlocal
if not defined DEVKITPRO set "DEVKITPRO=C:\devkitPro"
if not defined JOBS set "JOBS=2"
set "DKP_BASH=%DEVKITPRO%\msys2\usr\bin\bash.exe"
rem The devkitPro installer sets DEVKITPRO=/opt/devkitpro (an MSYS path); fall back to the default install.
if not exist "%DKP_BASH%" set "DKP_BASH=C:\devkitPro\msys2\usr\bin\bash.exe"
if not exist "%DKP_BASH%" (
    echo devkitPro MSYS2 not found at "%DKP_BASH%". Install devkitPro or set DEVKITPRO.
    exit /b 1
)

for %%I in ("%~dp0..\..\..") do set "P2_REPO_WIN=%%~fI"
if not exist "%P2_REPO_WIN%\profiles\p2is\generated\generated_unit_0000.cpp" (
    echo Warning: no generated AOT units in profiles\p2is\generated. Run profiles\p2is\scripts\generate.ps1 first.
)

set "P2_RECONFIGURE="
if /i "%~1"=="reconfigure" (
    set "P2_RECONFIGURE=1"
    shift
)
set "P2_EXTRA="
:collect
if "%~1"=="" goto run
set "P2_EXTRA=%P2_EXTRA% %1"
shift
goto collect

:run
rem DEVKITPRO is a Windows path here; the login shell resets it to /opt/devkitpro.
"%DKP_BASH%" -lc "source /etc/profile.d/devkit-env.sh && cd \"$(cygpath -u \"$P2_REPO_WIN\")\" && if [ -n \"$P2_RECONFIGURE\" ] || [ ! -f out/3ds-p2is/build.ninja ]; then cmake -S . -B out/3ds-p2is -G Ninja -DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/3DS.cmake -DCMAKE_BUILD_TYPE=Release -DPSPRECOMP_PROFILE=p2is -DP2IS_3DS_HOT_AOT=ON -DPSPRECOMP_BUILD_TESTS=OFF $P2_EXTRA || exit 1; fi && cmake --build out/3ds-p2is --target Yakumo -j$JOBS"
if errorlevel 1 (
    echo Build failed.
    exit /b 1
)
echo Built: %P2_REPO_WIN%\out\3ds-p2is\bin\p2is.3dsx
endlocal
