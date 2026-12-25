$ErrorActionPreference = "Stop"

# Build Rust package helper and copy pkgmgr.exe next to manager.exe
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $root

& cargo build --release
if ($LASTEXITCODE -ne 0) {
    throw "cargo build failed with exit code $LASTEXITCODE"
}

$binary = Join-Path $root "target\release\pkgmgr.exe"
$target = Join-Path (Split-Path -Parent $root) "pkgmgr.exe"
Copy-Item $binary $target -Force

Write-Host "Build OK: $target"
