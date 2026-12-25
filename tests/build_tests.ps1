param(
    [ValidateSet("g++", "clang++")][string]$Compiler = "g++"
)

$ErrorActionPreference = "Stop"

# 构建 M2 测试用 stub 模块（不进主构建）
$testsDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent $testsDir
$source = Join-Path $testsDir "stub_module.cpp"
$outDir = Join-Path $testsDir "bin"
New-Item -ItemType Directory -Force -Path $outDir | Out-Null
$output = Join-Path $outDir "stub_module.exe"

& $Compiler -std=c++17 -O2 -static -static-libgcc -static-libstdc++ `
    -finput-charset=UTF-8 -fexec-charset=UTF-8 `
    -DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -DNOMINMAX `
    $source -o $output

if ($LASTEXITCODE -ne 0) {
    throw "stub 模块编译失败，退出码 $LASTEXITCODE"
}

Write-Host "Build OK: $output"
