@echo off
rem msvc-build.cmd <build dir> <dynarmic dir> <boost include dir> [clean]
rem Builds unspike.exe, unspike-launcher.exe, unspike-vpx.dll, unspike-dof.exe, register-vpx.exe
rem (+ unspike-vpxtool.exe) with MSVC + Ninja: finds Visual
rem Studio, configures the build dir the first time, then builds.
rem With "clean", cleans the build dir instead (the Makefile's make clean).
rem DYNARMIC_AZAHAR in the environment (optional): Azahar's dynarmic checkout,
rem to build unspike-azahar.exe as well.
rem FFMPEG in the environment: LGPL FFmpeg prefix (include\ and static lib\).
setlocal
rem Run from MSYS2's make (under Git Bash), the environment arrives nearly
rem empty: no TEMP (cl.exe fails with D8050 without it), no ProgramFiles, a
rem short PATH. Put back what the build needs.
if not defined SystemDrive set "SystemDrive=C:"
if not defined SystemRoot set "SystemRoot=%SystemDrive%\Windows"
set "PATH=%SystemRoot%\System32;%SystemRoot%;%SystemRoot%\System32\WindowsPowerShell\v1.0;%PATH%"
if not defined TEMP (
    if not exist "%~1\tmp" mkdir "%~1\tmp"
    set "TEMP=%~f1\tmp"
)
if not defined TMP set "TMP=%TEMP%"
set "PF=%ProgramFiles%"
if "%PF%"=="" set "PF=%SystemDrive%\Program Files"
set "PF86=%ProgramFiles(x86)%"
if "%PF86%"=="" set "PF86=%SystemDrive%\Program Files (x86)"
rem Visual Studio: vswhere if it is there, else the usual install folders
set "VSDIR="
set "VSWHERE=%PF86%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
    for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
)
if not defined VSDIR (
    for %%v in (18 2022 2019) do for %%e in (Community Professional Enterprise BuildTools) do (
        if not defined VSDIR if exist "%ProgramFiles%\Microsoft Visual Studio\%%v\%%e\VC\Auxiliary\Build\vcvars64.bat" set "VSDIR=%ProgramFiles%\Microsoft Visual Studio\%%v\%%e"
        if not defined VSDIR if exist "%ProgramFiles(x86)%\Microsoft Visual Studio\%%v\%%e\VC\Auxiliary\Build\vcvars64.bat" set "VSDIR=%ProgramFiles(x86)%\Microsoft Visual Studio\%%v\%%e"
    )
)
if not defined VSDIR (echo msvc-build: no Visual Studio with the C++ x64 tools found & exit /b 1)
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul || exit /b 1
if not defined FFMPEG (echo msvc-build: set FFMPEG to an LGPL FFmpeg prefix & exit /b 1)
if not exist "%~1\build.ninja" (
    cmake -S "%~dp0.." -B "%~1" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DS2_DYNARMIC_DIR="%~2" -DBoost_INCLUDE_DIR="%~3" -DS2_FFMPEG_DIR="%FFMPEG%" || exit /b 1
)
rem a build dir configured before DYNARMIC_AZAHAR was set (or with another path)
findstr /x /c:"S2_FFMPEG_DIR:PATH=%FFMPEG%" "%~1\CMakeCache.txt" >nul || (
    cmake -S "%~dp0.." -B "%~1" -DS2_FFMPEG_DIR="%FFMPEG%" || exit /b 1
)
if defined DYNARMIC_AZAHAR (
    findstr /x /c:"S2_DYNARMIC_AZAHAR_DIR:PATH=%DYNARMIC_AZAHAR%" "%~1\CMakeCache.txt" >nul || (
        cmake -S "%~dp0.." -B "%~1" -DS2_DYNARMIC_AZAHAR_DIR="%DYNARMIC_AZAHAR%" || exit /b 1
    )
)
if /i "%~4"=="clean" (
    cmake --build "%~1" --target clean || exit /b 1
    exit /b 0
)
cmake --build "%~1" --target unspike unspike-azahar unspike-launcher unspike-vpx unspike-dof register-vpx unspike-vpxtool rom-slim-test || exit /b 1
