param(
    [string]$StreamlineTag = "main"
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$ExternalDir = Join-Path $RepoRoot "external"
$StreamlineDir = Join-Path $ExternalDir "Streamline"

if (-not (Get-Command git -ErrorAction SilentlyContinue)) {
    Write-Error "Git was not found in PATH. Install Git for Windows before fetching NVIDIA Streamline SDK headers."
    exit 1
}

New-Item -ItemType Directory -Force -Path $ExternalDir | Out-Null

if (Test-Path $StreamlineDir) {
    Write-Host "Updating existing NVIDIA-RTX/Streamline checkout..."
    git -C $StreamlineDir fetch origin
    git -C $StreamlineDir checkout $StreamlineTag
    git -C $StreamlineDir pull --ff-only
} else {
    Write-Host "Cloning NVIDIA-RTX/Streamline (branch/tag: $StreamlineTag)..."
    git clone --depth 1 --branch $StreamlineTag https://github.com/NVIDIA-RTX/Streamline.git $StreamlineDir
}

Write-Host ""
Write-Host "Done! Official Streamline SDK headers are located at: $StreamlineDir\include"
Write-Host "Note: Streamline runtime binaries (sl.interposer.dll, sl.common.dll, sl.dlss_g.dll, sl.reflex.dll, sl.pcl.dll)"
Write-Host "must be downloaded from official NVIDIA Streamline Releases and placed in <RDR2>\streamline\."
