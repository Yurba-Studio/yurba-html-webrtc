# Copies yurba-html-webrtc.dll (and its .pdb, for crash reports) from the libwebrtc work folder to deps\webrtc\<cpu>, with the
# licence files of libwebrtc and the libraries in it (deps\webrtc\licenses), so the work folder can be deleted. Run
# after build.cmd. Then the build folder (out\<variant>, several GB) is deleted unless -KeepBuild: keep it while you
# change the glue in src/, which then relinks in seconds instead of a full rebuild.
param([string]$Out = 'x64.release', [string]$Work = '', [string]$Deps = '', [switch]$KeepBuild)

$ErrorActionPreference = 'Stop'
$workspace = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\..'))
if (-not $Work) { $Work = if ($env:YURBA_RTCBUILD) { $env:YURBA_RTCBUILD } else { Join-Path $workspace 'webrtcbuild' } }
if (-not $Deps) { $Deps = Join-Path $workspace 'deps\webrtc' }
$src = Join-Path $Work 'src'
$built = Join-Path $src "out\$Out"
$dll = Join-Path $built 'yurba-html-webrtc.dll'
if (-not (Test-Path $dll)) { throw "no ${dll}: run build.cmd $Out first" }
$cpu = ($Out -split '\.')[0]
$dst = Join-Path $Deps $cpu
New-Item -ItemType Directory -Force $dst | Out-Null
Copy-Item $dll $dst -Force
$pdb = Join-Path $built 'yurba-html-webrtc.dll.pdb'
if (Test-Path $pdb) { Copy-Item $pdb $dst -Force }

# the licences of what the DLL holds, one file per library, for YurbaBrowser's tools/scripts/third-party-notices.mjs
$licences = [ordered]@{
    'webrtc'         = @('LICENSE', 'PATENTS')
    'abseil'         = @('third_party\abseil-cpp\LICENSE')
    'boringssl'      = @('third_party\boringssl\src\LICENSE')
    'libvpx'         = @('third_party\libvpx\source\libvpx\LICENSE', 'third_party\libvpx\source\libvpx\PATENTS')
    'libaom'         = @('third_party\libaom\source\libaom\LICENSE', 'third_party\libaom\source\libaom\PATENTS')
    'dav1d'          = @('third_party\dav1d\libdav1d\COPYING')
    'opus'           = @('third_party\opus\src\COPYING')
    'libsrtp'        = @('third_party\libsrtp\LICENSE')
    'libyuv'         = @('third_party\libyuv\LICENSE', 'third_party\libyuv\PATENTS')
    'cxx'            = @('third_party\rust\chromium_crates_io\vendor\cxx-v1\LICENSE-MIT')
    'pffft'          = @('third_party\pffft\LICENSE')
    'rnnoise'        = @('third_party\rnnoise\COPYING')
    'perfetto'       = @('third_party\perfetto\LICENSE')
    'ooura-fft'      = @('common_audio\third_party\ooura\LICENSE')
    'spl-sqrt-floor' = @('common_audio\third_party\spl_sqrt_floor\LICENSE')
    'isac-fft'       = @('modules\third_party\fft\LICENSE')
    'g711'           = @('modules\third_party\g711\LICENSE')
    'g722'           = @('modules\third_party\g722\LICENSE')
}
$lic = Join-Path $Deps 'licenses'
New-Item -ItemType Directory -Force $lic | Out-Null
foreach ($name in $licences.Keys) {
    $text = ($licences[$name] | ForEach-Object { [IO.File]::ReadAllText((Join-Path $src $_)).Trim() }) -join "`n`n"
    [IO.File]::WriteAllText((Join-Path $lic "$name.txt"), $text + "`n")
}
$size = (Get-Item $dll).Length / 1MB
if (-not $KeepBuild) { Remove-Item -LiteralPath $built -Recurse -Force; Write-Host "build folder $built removed (-KeepBuild keeps it)" }
Write-Host ("yurba-html-webrtc.dll {0}: {1:N1} MB -> {2}" -f $Out, $size, $dst)
