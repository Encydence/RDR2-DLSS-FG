param(
    [ValidateSet("Release", "RelWithDebInfo", "Debug")]
    [string]$Configuration = "Release",
    [switch]$UseOfficialStreamlineSdk
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$BuildDir = Join-Path $RepoRoot "build"

if (-not (Get-Command cmake -ErrorAction SilentlyContinue)) {
    Write-Error "Nie znaleziono 'cmake' w PATH. Zainstaluj CMake 3.24+ oraz Visual Studio 2022 Build Tools (Desktop development with C++)."
    exit 1
}

$cmakeArgs = @(
    "-S", $RepoRoot,
    "-B", $BuildDir,
    "-A", "x64",
    "-DBUILD_DXGI_PROXY=ON",
    "-DBUILD_ASI_PLUGIN=ON",
    "-DFETCH_MINHOOK=ON"
)

if ($UseOfficialStreamlineSdk) {
    $slDir = Join-Path $RepoRoot "external\Streamline"
    if (-not (Test-Path (Join-Path $slDir "include\sl.h"))) {
        Write-Error "Brak oficjalnego Streamline SDK w '$slDir'. Uruchom najpierw .\scripts\fetch_dependencies.ps1."
        exit 1
    }
    $cmakeArgs += "-DUSE_OFFICIAL_STREAMLINE_SDK=ON"
    $cmakeArgs += "-DSTREAMLINE_SDK_DIR=$slDir"
}

Write-Host "Konfigurowanie projektu CMake ($Configuration, x64)..."
& cmake @cmakeArgs

Write-Host "Budowanie dxgi.dll oraz RDR2_DLSSG_Reflex2.asi..."
& cmake --build $BuildDir --config $Configuration --parallel

$OutDir = Join-Path $BuildDir $Configuration
$DistDir = Join-Path $RepoRoot "dist"
New-Item -ItemType Directory -Force -Path $DistDir | Out-Null

foreach ($artifact in @("dxgi.dll", "RDR2_DLSSG_Reflex2.asi")) {
    $src = Join-Path $OutDir $artifact
    if (Test-Path $src) {
        Copy-Item -Force $src (Join-Path $DistDir $artifact)
    }
}
Copy-Item -Force (Join-Path $RepoRoot "config\RDR2_DLSSG_Reflex2.ini") (Join-Path $DistDir "RDR2_DLSSG_Reflex2.ini")

Write-Host ""
Write-Host "Budowanie zakończone! Pliki gotowe do instalacji w katalogu: $DistDir"
