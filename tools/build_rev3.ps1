# Build NucleoOS P4 for ESP32-P4 chip revision 3.x (late-2026 Guition boards) into build_rev3\.
#
#   powershell -ExecutionPolicy Bypass -File tools\build_rev3.ps1 [-Idf D:\esp\esp-idf-v5.5.6] [-Clean]
#
# Same sources as the rev 0.x/1.x build, plus sdkconfig.defaults.rev3: chip rev >= 3.0, the panel
# profile for the new glass batch (components/nv_panel), the PLLREF DSI clock, PSRAM kept executable for
# AOT apps, its own update channel (ota/v2-rev3) and a rev 3.x recovery. ESP-IDF 5.5.6 or newer is
# required: 5.5.2's early rev-3 support cold-boot-fails on rev 3.2 silicon.
# Publish the result like any build: python tools\dist.py firmware --bin build_rev3\nucleos-anima.bin
# (dist.py reads the chip revision from the image and picks the rev 3.x channel, asset and flasher).
param(
    [string]$Idf = 'D:\esp\esp-idf-v5.5.6',
    [string]$ToolsPath = 'D:\esp\tools',
    [switch]$Clean
)
$ErrorActionPreference = 'Continue'
$root = Split-Path $PSScriptRoot -Parent
# Release zips carry version.txt; git checkouts only tools/cmake/version.cmake.
$ver = (Get-Content (Join-Path $Idf 'version.txt') -ErrorAction SilentlyContinue | Select-Object -First 1)
if (-not $ver) {
    $vc = Get-Content (Join-Path $Idf 'tools\cmake\version.cmake') -Raw -ErrorAction SilentlyContinue
    if ($vc -match 'IDF_VERSION_MAJOR\s+(\d+)[\s\S]*IDF_VERSION_MINOR\s+(\d+)[\s\S]*IDF_VERSION_PATCH\s+(\d+)') {
        $ver = "v$($Matches[1]).$($Matches[2]).$($Matches[3])"
    }
}
if (-not $ver) { throw "no ESP-IDF at $Idf" }
$v = [version](($ver -replace '^v', '') -replace '[^0-9.].*$', '')
if ($v -lt [version]'5.5.6') { throw "ESP-IDF $ver is too old for rev 3.x silicon: 5.5.6 or newer" }

$env:IDF_TOOLS_PATH = $ToolsPath
$env:IDF_CCACHE_ENABLE = '0'
. (Join-Path $Idf 'export.ps1') *> $null
Set-Location $root
if ($Clean -and (Test-Path build_rev3)) { Remove-Item -Recurse -Force build_rev3 }
idf.py -B build_rev3 -DSDKCONFIG=build_rev3/sdkconfig "-DSDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.rev3" build
if ($LASTEXITCODE -ne 0) { throw "build failed ($LASTEXITCODE)" }
$bin = Join-Path $root 'build_rev3\nucleos-anima.bin'
$h = [IO.File]::ReadAllBytes($bin)[0..18]
$min = $h[15] + 256 * $h[16]; $max = $h[17] + 256 * $h[18]
"BUILT $bin | chip rev v$([math]::Floor($min/100)).$($min%100) - v$([math]::Floor($max/100)).$($max%100) | ESP-IDF $ver"
