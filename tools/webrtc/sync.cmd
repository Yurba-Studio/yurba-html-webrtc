@echo off
rem Syncs WebRTC branch-heads/8078 (the branch Chrome 156 ships). Run apply-patches.ps1 after it: a sync undoes the patches.
setlocal
call "%~dp0env.cmd"
set DEPOT_TOOLS_UPDATE=0
set GIT_CACHE_PATH=
cd /d "%YURBA_RTCBUILD%"
call gclient sync --no-history -D --force --revision src@refs/branch-heads/8078 -j 8 || exit /b 1
rem drop what builds never read: git history, Rust debug symbols, test data, Android and iOS trees, caches (trim.sh)
"%ProgramFiles%\Git\bin\bash.exe" "%~dp0trim.sh" || exit /b 1
echo SYNC_DONE
