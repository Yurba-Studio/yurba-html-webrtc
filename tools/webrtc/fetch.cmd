@echo off
rem Fetches depot_tools and WebRTC, syncs and patches it. Run once; ~8 GB.
setlocal
call "%~dp0env.cmd"
if not exist "%YURBA_RTCBUILD%\depot_tools" (
    git clone --depth 1 https://chromium.googlesource.com/chromium/tools/depot_tools.git "%YURBA_RTCBUILD%\depot_tools" || exit /b 1
)
set DEPOT_TOOLS_UPDATE=1
cd /d "%YURBA_RTCBUILD%"
call gclient --version
copy /y "%~dp0gclient.txt" "%YURBA_RTCBUILD%\.gclient" >nul
call "%~dp0sync.cmd" || exit /b 1
if exist "%~dp0apply-patches.ps1" powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0apply-patches.ps1" || exit /b 1
echo FETCH_DONE
