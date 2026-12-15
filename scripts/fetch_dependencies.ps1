param(
    [string]$StreamlineTag = "main"
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$ExternalDir = Join-Path $RepoRoot "external"
$StreamlineDir = Join-Path $ExternalDir "Streamline"

if (-not (Get-Command git -ErrorAction SilentlyContinue)) {
    Write-Error "Nie znaleziono 'git' w PATH. Zainstaluj Git for Windows przed pobraniem NVIDIA Streamline SDK."
    exit 1
}

New-Item -ItemType Directory -Force -Path $ExternalDir | Out-Null

if (Test-Path $StreamlineDir) {
    Write-Host "Aktualizowanie istniejącego repozytorium NVIDIA-RTX/Streamline..."
    git -C $StreamlineDir fetch origin
    git -C $StreamlineDir checkout $StreamlineTag
    git -C $StreamlineDir pull --ff-only
} else {
    Write-Host "Klonowanie NVIDIA-RTX/Streamline (gałąź/tag: $StreamlineTag)..."
    git clone --depth 1 --branch $StreamlineTag https://github.com/NVIDIA-RTX/Streamline.git $StreamlineDir
}

Write-Host ""
Write-Host "Gotowe! Nagłówki Streamline SDK znajdują się w: $StreamlineDir\include"
Write-Host "Uwaga: Binarne wtyczki Streamline (sl.interposer.dll, sl.dlss_g.dll, sl.reflex.dll, sl.pcl.dll, sl.latewarp.dll)"
Write-Host "należy pobrać z oficjalnej paczki NVIDIA Streamline / Reflex 2 SDK (NVIDIA Developer Portal)"
Write-Host "i umieścić w katalogu <RDR2>\streamline\."
