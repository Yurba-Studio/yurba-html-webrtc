@echo off
rem Builds yurba-html-webrtc.dll (the engine glue linked with libwebrtc) in src\out\<variant>: build.cmd x64.release [jobs].
rem Then export.ps1 copies it to deps\webrtc.
setlocal
set OUT=%1
if "%OUT%"=="" set OUT=x64.release
set JOBS=%2
if "%JOBS%"=="" set JOBS=6
if not exist "%~dp0args\%OUT%.gn" (echo no args\%OUT%.gn & exit /b 1)
call "%~dp0env.cmd"
set DEPOT_TOOLS_UPDATE=0
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0apply-patches.ps1"
if errorlevel 1 (echo PATCH_FAILED & exit /b 1)
for %%i in ("%~dp0..\..\..") do set "WS=%%~fi"
cd /d "%YURBA_RTCBUILD%\src"
if not exist "out\%OUT%" mkdir "out\%OUT%"
copy /y "%~dp0args\%OUT%.gn" "out\%OUT%\args.gn" >nul
rem the glue's sources: GN takes a path outside the checkout as /D:/...
echo yurba_workspace = "/%WS:\=/%">> "out\%OUT%\args.gn"
call gn gen "out\%OUT%"
if errorlevel 1 (echo GN_FAILED & exit /b 1)
rem YURBA_NINJA_FLAGS: more ninja flags, such as -k 0 to see every failing file at once
call autoninja -C "out\%OUT%" yurba-html-webrtc -j %JOBS% %YURBA_NINJA_FLAGS%
if errorlevel 1 (echo BUILD_FAILED & exit /b 1)
echo BUILD_DONE
