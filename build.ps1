param(
    # 编译器：MinGW g++（默认）或 clang++（MinGW 运行时）
    [ValidateSet("g++", "clang++")][string]$Compiler = "g++",
    # 输出路径，默认 manager 根目录 manager.exe
    [string]$Output = ""
)

$ErrorActionPreference = "Stop"

# Build WebsiteBlocker Manager with MinGW toolchain (g++ / clang++)
$root = Split-Path -Parent $MyInvocation.MyCommand.Path

# 图标以 icon.ico.b64 文本保存，缺失或损坏时还原
$iconScript = Join-Path $root "scripts\materialize-icon.ps1"
if (Test-Path -LiteralPath $iconScript) { & $iconScript | Out-Null }

$sources = @(
    "src/main.cpp"
    "src/backend.cpp"
    "src/http.cpp"
    "src/json.cpp"
    "src/state.cpp"
    "src/util.cpp"
    "src/package.cpp"
    "src/minijson.cpp"
    "src/semver.cpp"
    "src/sha256.cpp"
    "src/job.cpp"
    "src/pipe.cpp"
    "src/runtime.cpp"
    "src/modules.cpp"
) | ForEach-Object { Join-Path $root $_ }

if ([string]::IsNullOrWhiteSpace($Output)) {
    $output = Join-Path $root "manager.exe"
} else {
    $output = $Output
}

# 资源文件：图标 + 版本信息
$rc = Join-Path $root "src\manager.rc"
$res = Join-Path $env:TEMP "wbm_manager_res.o"

& windres -I $root -i $rc -o $res
if ($LASTEXITCODE -ne 0) {
    throw "windres failed with exit code $LASTEXITCODE"
}

$flags = @(
    "-std=c++17", "-O2", "-static",
    "-DUNICODE", "-D_UNICODE", "-DWIN32_LEAN_AND_MEAN", "-DNOMINMAX"
)
if ($Compiler -eq "g++") {
    # clang 的驱动不支持 -fexec-charset，字符集选项只给 g++
    $flags += @("-finput-charset=UTF-8", "-fexec-charset=UTF-8", "-static-libgcc", "-static-libstdc++")
}

& $Compiler @flags $sources $res -lwinhttp -lbcrypt -o $output

if ($LASTEXITCODE -ne 0) {
    throw "Build failed with exit code $LASTEXITCODE"
}

Remove-Item $res -ErrorAction SilentlyContinue
Write-Host "Build OK: $output"
