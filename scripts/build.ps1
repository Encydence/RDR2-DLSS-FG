param(
    [ValidateSet("Release", "RelWithDebInfo", "Debug")]
    [string]$Configuration = "Release",
    [switch]$UseOfficialStreamlineSdk
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$BuildDir = Join-Path $RepoRoot "build"

if (-not (Get-Command cmake -ErrorAction SilentlyContinue)) {
    Write-Error "CMake was not found in PATH. Install CMake 3.24+ and Visual Studio Build Tools (Desktop development with C++)."
    exit 1
}

$cmakeArgs = @(
    "-S", $RepoRoot,
    "-B", $BuildDir,
    "-A", "x64",
    "-DCMAKE_POLICY_VERSION_MINIMUM=3.5",
    "-DBUILD_DXGI_PROXY=ON",
    "-DBUILD_ASI_PLUGIN=ON",
    "-DFETCH_MINHOOK=ON"
)

if ($UseOfficialStreamlineSdk) {
    $slDir = Join-Path $RepoRoot "external\Streamline"
    if (-not (Test-Path (Join-Path $slDir "include\sl.h"))) {
        Write-Error "Official Streamline SDK headers not found in '$slDir'. Run .\scripts\fetch_dependencies.ps1 first."
        exit 1
    }
    $cmakeArgs += "-DUSE_OFFICIAL_STREAMLINE_SDK=ON"
    $cmakeArgs += "-DSTREAMLINE_SDK_DIR=$slDir"
}

Write-Host "Configuring CMake ($Configuration, x64)..."
& cmake @cmakeArgs

Write-Host "Building dxgi.dll and RDR2_DLSS_FG.asi..."
& cmake --build $BuildDir --config $Configuration --parallel

$OutDir = Join-Path $BuildDir $Configuration
$DistDir = Join-Path $RepoRoot "dist"
New-Item -ItemType Directory -Force -Path $DistDir | Out-Null

foreach ($artifact in @("dxgi.dll", "RDR2_DLSS_FG.asi")) {
    $src = Join-Path $OutDir $artifact
    if (Test-Path $src) {
        Copy-Item -Force $src (Join-Path $DistDir $artifact)
    }
}
Copy-Item -Force (Join-Path $RepoRoot "config\RDR2_DLSS_FG.ini") (Join-Path $DistDir "RDR2_DLSS_FG.ini")
Copy-Item -Force (Join-Path $RepoRoot "scripts\download_streamline.bat") (Join-Path $DistDir "download_streamline.bat")

Write-Host ""
Write-Host "Build complete! Distributable files are ready in: $DistDir"
