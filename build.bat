@echo off
setlocal
echo ===================================================
echo     BUILDING BlueDumpCpp / Snoopology (x64)
echo ===================================================
echo.

set "SLN=%~dp0BlueDumpCpp.sln"
set "MSBUILD="

where msbuild >nul 2>nul
if %ERRORLEVEL% EQU 0 (
    set "MSBUILD=msbuild"
    goto build
)

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
    for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.Component.MSBuild -find MSBuild\**\Bin\MSBuild.exe`) do (
        set "MSBUILD=%%i"
    )
)

if not defined MSBUILD (
    echo ERROR: MSBuild was not found.
    echo Install Visual Studio with the "Desktop development with C++" workload,
    echo or run this script from a Developer Command Prompt for VS.
    exit /b 1
)

:build
echo [INFO] Using MSBuild: "%MSBUILD%"
echo.
"%MSBUILD%" "%SLN%" /t:Rebuild /p:Configuration=Release /p:Platform=x64 /nologo
if %ERRORLEVEL% NEQ 0 (
    echo.
    echo BUILD FAILED.
    exit /b %ERRORLEVEL%
)

echo.
echo BUILD SUCCESSFUL.
echo Output: bin\x64\Release\Snoopology.exe
echo Note: copy the "assets" and "data" folders next to the exe if you move it.
exit /b 0
