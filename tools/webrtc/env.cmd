@echo off
rem Keeps depot_tools and every cache in the work folder, so nothing goes to C: or the user profile.
if "%YURBA_RTCBUILD%"=="" for %%i in ("%~dp0..\..\..\webrtcbuild") do set "YURBA_RTCBUILD=%%~fi"
if not exist "%YURBA_RTCBUILD%\tmp" mkdir "%YURBA_RTCBUILD%\tmp"
set "PATH=%YURBA_RTCBUILD%\depot_tools;%PATH%"
set DEPOT_TOOLS_WIN_TOOLCHAIN=0
set "TEMP=%YURBA_RTCBUILD%\tmp"
set "TMP=%YURBA_RTCBUILD%\tmp"
set "VPYTHON_VIRTUALENV_ROOT=%YURBA_RTCBUILD%\vpython-root"
set "CIPD_CACHE_DIR=%YURBA_RTCBUILD%\cipd-cache"
rem GN finds Visual Studio 2026 by this
if "%vs2026_install%"=="" for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -prerelease -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "vs2026_install=%%i"
