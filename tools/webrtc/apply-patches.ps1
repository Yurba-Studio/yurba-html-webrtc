# Local changes to the libwebrtc checkout; run it again after sync.cmd (fetch.cmd does).
# The build scripts pin a Windows SDK (10.0.28000.0 on M156) and its newest NTDDI_VERSION: they get the newest SDK
# installed here and the newest version that SDK knows instead.
param([string]$Work = '')

$ErrorActionPreference = 'Stop'
if (-not $Work) { $Work = if ($env:YURBA_RTCBUILD) { $env:YURBA_RTCBUILD } else { [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\..\webrtcbuild')) } }
$src = Join-Path $Work 'src'
$kits = "${env:ProgramFiles(x86)}\Windows Kits\10\Include"
$sdk = Get-ChildItem $kits -Directory | Where-Object { $_.Name -match '^10\.0\.\d+\.0$' -and (Test-Path (Join-Path $_.FullName 'um\windows.h')) } |
    Sort-Object { [version]$_.Name } | Select-Object -Last 1
if (-not $sdk) { throw "no Windows SDK in $kits" }
foreach ($f in 'build\toolchain\win\setup_toolchain.py', 'build\vs_toolchain.py') {
    $p = Join-Path $src $f
    $text = [IO.File]::ReadAllText($p)
    $new = [regex]::Replace($text, "(?m)^SDK_VERSION = '[^']*'.*$", "SDK_VERSION = '$($sdk.Name)'  # local: the installed SDK")
    if ($new -ne $text) { [IO.File]::WriteAllText($p, $new); Write-Host "patched $f -> $($sdk.Name)" }
}
# NTDDI_VERSION: the one the SDK itself is made for
$ver = Get-Content (Join-Path $sdk.FullName 'shared\sdkddkver.h') | Select-String '^#define WDK_NTDDI_VERSION\s+(NTDDI_\w+)' |
    ForEach-Object { $_.Matches[0].Groups[1].Value } | Select-Object -First 1
if (-not $ver) { throw "no WDK_NTDDI_VERSION in the SDK $($sdk.Name)" }
$p = Join-Path $src 'build\config\win\BUILD.gn'
$text = [IO.File]::ReadAllText($p)
$new = [regex]::Replace($text, '"NTDDI_VERSION=NTDDI_\w+",[^
]*', "`"NTDDI_VERSION=$ver`",  # local: the installed SDK")
if ($new -ne $text) { [IO.File]::WriteAllText($p, $new); Write-Host "patched build\config\win\BUILD.gn -> $ver" }
# the DLL CRT (/MD), like the programs that load yurba-html-webrtc.dll
$text = [IO.File]::ReadAllText($p)
$new = [regex]::Replace($text, '# Desktop Windows: static CRT\.(\r?\n\s*)configs = \[ ":static_crt" \]', '# local: the DLL CRT$1configs = [ ":dynamic_crt" ]')
if ($new -ne $text) { [IO.File]::WriteAllText($p, $new); Write-Host 'patched build\config\win\BUILD.gn -> dynamic CRT' }
elseif ($text -notmatch '# local: the DLL CRT') { throw 'build\config\win\BUILD.gn: no static CRT line to change' }
# the yurba-html-webrtc target (BUILD.gn next to this script)
$dst = Join-Path $src 'yurba-html-webrtc'
New-Item -ItemType Directory -Force $dst | Out-Null
Copy-Item (Join-Path $PSScriptRoot 'yurba-html-webrtc\BUILD.gn') $dst -Force
# GN loads only the build files the root reaches: the default group names it
$root = Join-Path $src 'BUILD.gn'
$text = [IO.File]::ReadAllText($root)
if ($text -notmatch '"//yurba-html-webrtc"') {
    $new = $text.Replace('    deps = [ ":webrtc" ]', '    deps = [ ":webrtc", "//yurba-html-webrtc" ]  # local: yurba-html-webrtc.dll')
    if ($new -eq $text) { throw 'BUILD.gn: no default group to add //yurba-html-webrtc to' }
    [IO.File]::WriteAllText($root, $new)
    Write-Host 'patched BUILD.gn (default group)'
}
# Source fixes for the MSVC standard library (libwebrtc is tested with libc++). optional<T>::emplace() with no
# arguments needs is_default_constructible<T>, which MSVC's library has already cached as false for a nested struct
# with member initializers (it was asked while the outer class was incomplete): construct the value explicitly.
$fixes = @(
    @{ File = 'call\rtp_config.cc'; Old = 'stream_config.rtx.emplace();'; New = 'stream_config.rtx.emplace(RtpStreamConfig::Rtx());  // local: MSVC STL' }
)
foreach ($fx in $fixes) {
    $p = Join-Path $src $fx.File
    $text = [IO.File]::ReadAllText($p)
    if ($text.Contains($fx.New)) { continue }
    if (-not $text.Contains($fx.Old)) { throw "$($fx.File): '$($fx.Old)' not found" }
    [IO.File]::WriteAllText($p, $text.Replace($fx.Old, $fx.New))
    Write-Host "patched $($fx.File)"
}
