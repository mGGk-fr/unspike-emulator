@echo off
rem register-vpx.cmd - registers unspike-vpx.dll (UnSpike.Controller, the Visual
rem Pinball connector) for the current Windows user. No administrator needed:
rem the DLL writes under HKCU\Software\Classes.
rem
rem   register-vpx.cmd        register the unspike-vpx.dll beside this script
rem   register-vpx.cmd /u     unregister it
rem
rem The launcher's "Prepare table" registers it too; run this after moving or
rem copying the UnSpike folder, or when a table says it cannot find
rem UnSpike.Controller.
setlocal
set "DLL=%~dp0unspike-vpx.dll"
if not exist "%DLL%" (
    echo unspike-vpx.dll is not beside this script: "%DLL%"
    exit /b 1
)

rem the 64-bit regsvr32, even from a 32-bit prompt
set "REGSVR=%SystemRoot%\System32\regsvr32.exe"
if exist "%SystemRoot%\Sysnative\regsvr32.exe" set "REGSVR=%SystemRoot%\Sysnative\regsvr32.exe"

if /i "%~1"=="/u" (
    "%REGSVR%" /s /u "%DLL%"
    if errorlevel 1 (
        echo Could not unregister "%DLL%".
        exit /b 1
    )
    echo UnSpike.Controller unregistered for %USERNAME%.
    exit /b 0
)

"%REGSVR%" /s "%DLL%"
if errorlevel 1 (
    echo Could not register "%DLL%".
    exit /b 1
)
reg query "HKCU\Software\Classes\UnSpike.Controller\CLSID" >nul 2>&1
if errorlevel 1 (
    echo regsvr32 ran, but UnSpike.Controller is not in HKCU\Software\Classes.
    exit /b 1
)
echo UnSpike.Controller registered for %USERNAME%: "%DLL%"
exit /b 0
