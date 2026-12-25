param()

$ErrorActionPreference = "Stop"

# The repository stores the icon as base64 text (icon.ico.b64) so that binary
# files are not required to create the project; this script restores icon.ico.
$root = Split-Path -Parent $PSScriptRoot
$base64 = Join-Path $root "icon.ico.b64"
$target = Join-Path $root "icon.ico"

function Test-IcoFile {
    param([string]$File)
    if (-not (Test-Path -LiteralPath $File)) { return $false }
    $bytes = [System.IO.File]::ReadAllBytes($File)
    if ($bytes.Length -lt 6) { return $false }
    return ($bytes[0] -eq 0 -and $bytes[1] -eq 0 -and $bytes[2] -eq 1 -and $bytes[3] -eq 0)
}

if (Test-IcoFile -File $target) {
    Write-Host "icon.ico already available: $target"
    exit 0
}

if (-not (Test-Path -LiteralPath $base64)) {
    Write-Host "icon.ico.b64 not found, skip icon restore" -ForegroundColor Yellow
    exit 0
}

$text = (Get-Content -LiteralPath $base64 -Raw) -replace "\s", ""
$bytes = [System.Convert]::FromBase64String($text)
[System.IO.File]::WriteAllBytes($target, $bytes)
Write-Host ("icon.ico restored from icon.ico.b64 ({0} bytes)" -f $bytes.Length)
