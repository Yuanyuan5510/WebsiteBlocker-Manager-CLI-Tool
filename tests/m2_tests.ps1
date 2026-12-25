param(
    [string]$Manager = "",
    [string]$Stub = "",
    [switch]$SkipSlow
)

$ErrorActionPreference = "Stop"

# M2 验收测试：Job Object + 命名管道 IPC + 崩溃监控（规范 §1 / §8）
$testsDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent $testsDir
if ([string]::IsNullOrWhiteSpace($Manager)) { $Manager = Join-Path $root "manager.exe" }
$stub = if ([string]::IsNullOrWhiteSpace($Stub)) { Join-Path $testsDir "bin\stub_module.exe" } else { $Stub }

if (-not (Test-Path -LiteralPath $Manager)) { throw "缺少 manager.exe：$Manager" }
if (-not (Test-Path -LiteralPath $stub)) { throw "缺少 stub_module.exe，请先运行 tests\build_tests.ps1" }

$work = Join-Path $env:TEMP ("wbm_m2_" + [Guid]::NewGuid().ToString("N").Substring(0, 8))
$active = Join-Path $work "WebsiteBlocker\manager\modules\demo\active"
New-Item -ItemType Directory -Force -Path $active | Out-Null
Copy-Item -LiteralPath $stub -Destination (Join-Path $active "stub_module.exe")

$manifest = @'
{
  "schemaVersion": 1,
  "name": "demo",
  "version": "1.0.0",
  "abiVersion": 1,
  "entry": "stub_module.exe"
}
'@
Set-Content -LiteralPath (Join-Path $active "manifest.json") -Value $manifest -Encoding UTF8

# 隔离宿主数据目录，避免污染真实环境
$env:LOCALAPPDATA = $work
$env:APPDATA = $work

$script:passed = 0
$script:failed = 0

function Assert-True {
    param([bool]$Condition, [string]$Message)
    if ($Condition) {
        $script:passed++
        Write-Host ("  [通过] " + $Message)
    } else {
        $script:failed++
        Write-Host ("  [失败] " + $Message) -ForegroundColor Red
    }
}

function Get-ChildPids {
    param([int]$ParentPid)
    $items = Get-CimInstance Win32_Process -Filter "ParentProcessId=$ParentPid" -ErrorAction SilentlyContinue
    if ($null -eq $items) { return @() }
    return @($items | ForEach-Object { [int]$_.ProcessId })
}

function Read-Text {
    param([string]$Path)
    if (-not (Test-Path -LiteralPath $Path)) { return "" }
    try { return (Get-Content -LiteralPath $Path -Raw -ErrorAction Stop) } catch { return "" }
}

function Invoke-ModRun {
    param(
        [string[]]$ModuleArgs,
        [int]$TimeoutSec = 40,
        [string[]]$Options = @()
    )
    $stdout = Join-Path $work "run_out.txt"
    $stderr = Join-Path $work "run_err.txt"
    $arguments = @("mod", "run", "demo") + $Options + @("--") + $ModuleArgs
    $proc = Start-Process -FilePath $Manager -ArgumentList $arguments -NoNewWindow -PassThru `
        -RedirectStandardOutput $stdout -RedirectStandardError $stderr
    $exited = $proc.WaitForExit($TimeoutSec * 1000)
    if (-not $exited) {
        try { Stop-Process -Id $proc.Id -Force -ErrorAction Stop } catch {}
        return [pscustomobject]@{ Output = (Read-Text $stdout); ExitCode = -1; TimedOut = $true; Pid = $proc.Id }
    }
    $proc.WaitForExit()
    return [pscustomobject]@{
        Output = (Read-Text $stdout)
        ExitCode = $proc.ExitCode
        TimedOut = $false
        Pid = $proc.Id
    }
}

Write-Host "M2 测试数据目录: $work"
Write-Host ""

# T1 启动 → 握手 → 请求/响应 → 正常退出
Write-Host "== T1 启动 / 握手 / ping 请求响应 =="
$r = Invoke-ModRun @("--mode=once")
Assert-True ($r.Output -match "\[握手\] 成功") "管道握手成功"
Assert-True ($r.Output -match '"pong":true') "收到 ping 响应"
Assert-True ($r.Output -match "\[结果\] 模块退出码 0") "模块退出码 0"
Assert-True ($r.ExitCode -eq 0) "manager 返回 0"
Write-Host ""

# T2 模块 ExitProcess(1) → 崩溃 5003
Write-Host "== T2 模块 ExitProcess(1) → 5003 =="
$r = Invoke-ModRun @("--no-restart", "--mode=crash")
Assert-True ($r.Output -match "5003") "上报崩溃 5003"
Assert-True ($r.Output -match "退出码 1") "事件包含退出码 1"
Assert-True ($r.ExitCode -eq 1) "manager 返回 1"
Write-Host ""

# T3 访问违例 → 5003 且含异常码
Write-Host "== T3 模块访问违例 → 5003 含 0xC0000005 =="
$r = Invoke-ModRun @("--no-restart", "--mode=seh")
Assert-True ($r.Output -match "5003") "上报崩溃 5003"
Assert-True ($r.Output -match "0xC0000005") "包含异常码 0xC0000005"
Write-Host ""

# T4 ExitProcess(0) 不记崩溃
Write-Host "== T4 模块 ExitProcess(0) 不记崩溃 =="
$r = Invoke-ModRun @("--mode=exit0")
Assert-True ($r.Output -notmatch "5003") "未记崩溃"
Assert-True ($r.Output -match "\[结果\] 模块退出码 0") "退出码 0"
Assert-True ($r.ExitCode -eq 0) "manager 返回 0"
Write-Host ""

# T5 模块不连管道 → 10s 握手超时 5002
if (-not $SkipSlow) {
    Write-Host "== T5 模块不连接管道 → 10 秒握手超时（5002）=="
    $watch = [Diagnostics.Stopwatch]::StartNew()
    $r = Invoke-ModRun @("--mode=noconnect") 40
    $watch.Stop()
    Assert-True ($r.Output -match "5002") "上报 5002"
    Assert-True ($watch.Elapsed.TotalSeconds -ge 9 -and $watch.Elapsed.TotalSeconds -lt 25) `
        ("握手超时约 10 秒（实际 " + [math]::Round($watch.Elapsed.TotalSeconds, 1) + "s）")
    Assert-True ($r.Output -notmatch "5003") "超时不记为崩溃"
    Assert-True ($r.ExitCode -eq 1) "manager 返回 1"
    Write-Host ""
}

# T6 超大帧 → 5002 且不 OOM
Write-Host "== T6 超大帧（length=0xFFFFFFFF）→ 5002 =="
$r = Invoke-ModRun @("--mode=hugeframe")
Assert-True ($r.Output -match "5002") "上报 5002"
Assert-True ($r.Output -match "帧长度超限") "提示帧长度超限"
Assert-True ($r.Output -notmatch "5003") "不记为崩溃"
Write-Host ""

# T7 外部杀掉模块 → 崩溃 5003
Write-Host "== T7 外部杀掉模块 → 5003 =="
$stdout = Join-Path $work "t7_out.txt"
$stderr = Join-Path $work "t7_err.txt"
$proc = Start-Process -FilePath $Manager -ArgumentList @("mod", "run", "demo", "--no-restart", "--", "--mode=echo") `
    -NoNewWindow -PassThru -RedirectStandardOutput $stdout -RedirectStandardError $stderr
$stubPid = 0
for ($i = 0; $i -lt 100; $i++) {
    Start-Sleep -Milliseconds 100
    $children = Get-ChildPids -ParentPid $proc.Id
    if ($children.Count -gt 0) { $stubPid = $children[0] }
    if ($stubPid -gt 0 -and (Read-Text $stdout) -match "\[握手\] 成功") { break }
}
Assert-True ($stubPid -gt 0) "解析到模块进程 PID"
if ($stubPid -gt 0) { Stop-Process -Id $stubPid -Force -ErrorAction SilentlyContinue }
$exited = $proc.WaitForExit(20000)
$output = Read-Text $stdout
Assert-True ($exited) "宿主检测到模块退出"
Assert-True ($output -match "5003") "外部 kill 记为崩溃 5003"
Write-Host ""

# T8 宿主被强杀 → 模块与孙进程全部消失
Write-Host "== T8 宿主被强杀 → 模块与孙进程全部消失 =="
$stdout = Join-Path $work "t8_out.txt"
$stderr = Join-Path $work "t8_err.txt"
$proc = Start-Process -FilePath $Manager -ArgumentList @("mod", "run", "demo", "--", "--mode=grandchild") `
    -NoNewWindow -PassThru -RedirectStandardOutput $stdout -RedirectStandardError $stderr
$stubPid = 0
$childPid = 0
for ($i = 0; $i -lt 100; $i++) {
    Start-Sleep -Milliseconds 100
    $children = Get-ChildPids -ParentPid $proc.Id
    if ($children.Count -gt 0) { $stubPid = $children[0] }
    if ($stubPid -gt 0) {
        $grand = Get-ChildPids -ParentPid $stubPid
        if ($grand.Count -gt 0) { $childPid = $grand[0] }
    }
    if ($stubPid -gt 0 -and $childPid -gt 0) { break }
}
Assert-True ($stubPid -gt 0) "模块进程已启动"
Assert-True ($childPid -gt 0) "孙进程已启动"
Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue  # 模拟 TerminateProcess 强杀宿主
Start-Sleep -Milliseconds 1000
$stubAlive = Get-Process -Id $stubPid -ErrorAction SilentlyContinue
$childAlive = if ($childPid -gt 0) { Get-Process -Id $childPid -ErrorAction SilentlyContinue } else { $null }
Assert-True ($null -eq $stubAlive) "宿主被强杀后模块进程消失（1s 内）"
Assert-True ($null -eq $childAlive) "宿主被强杀后孙进程消失（1s 内）"
if ($null -ne $stubAlive) { Stop-Process -Id $stubPid -Force -ErrorAction SilentlyContinue }
if ($null -ne $childAlive) { Stop-Process -Id $childPid -Force -ErrorAction SilentlyContinue }
Write-Host ""

# T9 优雅停止（WBM_RUN_STOP_AFTER_MS 测试钩子触发 StopModule）
Write-Host "== T9 优雅停止：SHUTDOWN → 退出码 0，不记崩溃 =="
$env:WBM_RUN_STOP_AFTER_MS = "1500"
$r = Invoke-ModRun @("--mode=echo") 40
Remove-Item Env:\WBM_RUN_STOP_AFTER_MS -ErrorAction SilentlyContinue
Assert-True ($r.Output -match "\[停止\] 到达设定时间") "触发 StopModule"
Assert-True ($r.Output -notmatch "5003") "优雅停止未误报崩溃"
Assert-True ($r.Output -notmatch "\[重启\]") "主动停止不触发自动重启"
Assert-True ($r.Output -match "\[结果\] 模块退出码 0") "模块退出码 0"
Assert-True ($r.ExitCode -eq 0) "manager 返回 0"
$stubPid = 0
if ($r.Output -match "PID (\d+)") { $stubPid = [int]$Matches[1] }
if ($stubPid -gt 0) {
    Assert-True ($null -eq (Get-Process -Id $stubPid -ErrorAction SilentlyContinue)) "模块进程已退出"
}
Write-Host ""

# T10 崩溃自动重启：首次崩溃后恢复运行（M5）
Write-Host "== T10 崩溃自动重启（crash-once 恢复）=="
$env:WBM_RUN_STOP_AFTER_MS = "5000"
$r = Invoke-ModRun -ModuleArgs @("--mode=crash-once") `
    -Options @("--restart", "2", "--restart-delay", "300", "--restart-window", "60") -TimeoutSec 60
Remove-Item Env:\WBM_RUN_STOP_AFTER_MS -ErrorAction SilentlyContinue
Assert-True ($r.Output -match "\[重启\] 第 1/2 次") "触发第 1 次自动重启"
Assert-True (([regex]::Matches($r.Output, "\[启动\]")).Count -ge 2) "重启后拉起新进程实例"
Assert-True ($r.Output -notmatch "崩溃超限") "未触发禁用"
Assert-True ($r.Output -match "\[结果\] 模块退出码 0") "重启后正常运行，停止退出码 0"
Assert-True ($r.ExitCode -eq 0) "manager 返回 0"
Write-Host ""

# T11 崩溃超限：重启次数用尽后禁用并上报 5003
Write-Host "== T11 崩溃超限 → 禁用（5003）=="
$r = Invoke-ModRun -ModuleArgs @("--mode=crash") `
    -Options @("--restart", "2", "--restart-delay", "200", "--restart-window", "60") -TimeoutSec 60
Assert-True ($r.Output -match "\[重启\] 第 1/2 次") "第 1 次自动重启"
Assert-True ($r.Output -match "\[重启\] 第 2/2 次") "第 2 次自动重启"
Assert-True ($r.Output -match "崩溃超限") "超限后禁用模块"
Assert-True (([regex]::Matches($r.Output, "\[崩溃 5003\]")).Count -eq 3) "共崩溃 3 次后停止重启"
Assert-True ($r.ExitCode -eq 1) "manager 返回 1"
Write-Host ""

# T12 正常退出不触发自动重启
Write-Host "== T12 正常退出不触发自动重启 =="
$r = Invoke-ModRun @("--mode=exit0")
Assert-True (([regex]::Matches($r.Output, "\[启动\]")).Count -eq 1) "只有一次启动"
Assert-True ($r.Output -notmatch "\[重启\]") "未触发自动重启"
Assert-True ($r.ExitCode -eq 0) "manager 返回 0"
Write-Host ""

# T13 移除运行中的模块：跨进程优雅停止（M4 停→换→启 的“停”）
Write-Host "== T13 移除运行中的模块（跨进程停止）=="
$stdout = Join-Path $work "t13_out.txt"
$stderr = Join-Path $work "t13_err.txt"
$runProc = Start-Process -FilePath $Manager -ArgumentList @("mod", "run", "demo", "--", "--mode=echo") `
    -NoNewWindow -PassThru -RedirectStandardOutput $stdout -RedirectStandardError $stderr
$ready = $false
for ($i = 0; $i -lt 100; $i++) {
    Start-Sleep -Milliseconds 100
    if ((Read-Text $stdout) -match "\[握手\] 成功") { $ready = $true; break }
}
Assert-True $ready "模块已启动并完成握手"
$registry = Join-Path $work "WebsiteBlocker\manager\modules\demo\.runtime.json"
Assert-True (Test-Path -LiteralPath $registry) "已写入运行态登记文件"
$removeOut = & $Manager mod remove demo 2>&1 | Out-String
$removeExit = $LASTEXITCODE
Assert-True ($removeExit -eq 0) "remove 返回 0"
Assert-True ($removeOut -match "检测到模块正在运行") "remove 前先停止运行中模块"
$runExited = $runProc.WaitForExit(20000)
$runOut = Read-Text $stdout
Assert-True $runExited "mod run 已退出"
Assert-True ($runOut -match "收到外部停止请求") "mod run 收到外部停止请求"
Assert-True ($null -eq (Get-Process -Id $runProc.Id -ErrorAction SilentlyContinue)) "宿主进程已消失"
Assert-True (-not (Test-Path -LiteralPath (Join-Path $work "WebsiteBlocker\manager\modules\demo\active"))) "模块目录已移除"
Write-Host ""

# T14 更新运行中的模块：停 → 换 → 启（本地 mock GitHub API）
Write-Host "== T14 更新运行中的模块（停→换→启）=="
$pkgRoot = Join-Path $work "pkg"
New-Item -ItemType Directory -Force -Path $pkgRoot | Out-Null
foreach ($ver in @("1.0.0", "1.1.0")) {
    $dir = Join-Path $pkgRoot "demo-$ver"
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    Copy-Item -LiteralPath $stub -Destination (Join-Path $dir "stub_module.exe")
    $mf = @"
{
  "schemaVersion": 1,
  "name": "demo",
  "version": "$ver",
  "abiVersion": 1,
  "entry": "stub_module.exe"
}
"@
    Set-Content -LiteralPath (Join-Path $dir "manifest.json") -Value $mf -Encoding UTF8
    Compress-Archive -Path (Join-Path $dir "*") -DestinationPath (Join-Path $pkgRoot "demo-$ver.zip") -Force
}

$port = 18000 + (Get-Random -Maximum 2000)
$apiBase = "http://127.0.0.1:$port"
$releasesFile = Join-Path $work "releases.json"
$releasesJson = @"
[
  { "tag_name": "v1.0.0", "prerelease": false, "draft": false,
    "assets": [ { "name": "demo-1.0.0.zip", "browser_download_url": "$apiBase/assets/demo-1.0.0.zip" } ] },
  { "tag_name": "v1.1.0", "prerelease": false, "draft": false,
    "assets": [ { "name": "demo-1.1.0.zip", "browser_download_url": "$apiBase/assets/demo-1.1.0.zip" } ] }
]
"@
Set-Content -LiteralPath $releasesFile -Value $releasesJson -Encoding UTF8

$mockJob = Start-Job -ArgumentList $port, $pkgRoot, $releasesFile -ScriptBlock {
    param($port, $pkgRoot, $releasesFile)
    $listener = [System.Net.Sockets.TcpListener]::new([System.Net.IPAddress]::Loopback, $port)
    $listener.Start()
    while ($true) {
        $client = $listener.AcceptTcpClient()
        try {
            $stream = $client.GetStream()
            $reader = New-Object System.IO.StreamReader($stream, [System.Text.Encoding]::ASCII, $false, 1024, $true)
            $requestLine = $reader.ReadLine()
            if ($null -eq $requestLine) { $client.Close(); continue }
            while ($true) {
                $line = $reader.ReadLine()
                if ($null -eq $line -or $line -eq "") { break }
            }
            $path = ($requestLine -split ' ')[1]
            if ($path -like "/repos/*") {
                $body = [System.Text.Encoding]::UTF8.GetBytes((Get-Content -LiteralPath $releasesFile -Raw))
                $header = "HTTP/1.1 200 OK`r`nContent-Type: application/json`r`nContent-Length: $($body.Length)`r`nConnection: close`r`n`r`n"
            } elseif ($path -like "/assets/*") {
                $file = Join-Path $pkgRoot ([System.IO.Path]::GetFileName($path))
                $body = [System.IO.File]::ReadAllBytes($file)
                $header = "HTTP/1.1 200 OK`r`nContent-Type: application/octet-stream`r`nContent-Length: $($body.Length)`r`nConnection: close`r`n`r`n"
            } else {
                $body = [byte[]]@()
                $header = "HTTP/1.1 404 Not Found`r`nContent-Length: 0`r`nConnection: close`r`n`r`n"
            }
            $hb = [System.Text.Encoding]::ASCII.GetBytes($header)
            $stream.Write($hb, 0, $hb.Length)
            if ($body.Length -gt 0) { $stream.Write($body, 0, $body.Length) }
            $stream.Flush()
        } catch {
        } finally {
            $client.Close()
        }
    }
}
Start-Sleep -Milliseconds 500

$env:WBM_MOD_API_BASE = $apiBase
$installOut = & $Manager mod install demo@1.0.0 --repo test/demo --force-insecure 2>&1 | Out-String
$installExit = $LASTEXITCODE
Assert-True ($installExit -eq 0) "mock 安装 1.0.0 成功"
$activeManifest = Join-Path $work "WebsiteBlocker\manager\modules\demo\active\manifest.json"
Assert-True ((Read-Text $activeManifest) -match '"1\.0\.0"') "active 为 1.0.0"

$stdout = Join-Path $work "t14_out.txt"
$stderr = Join-Path $work "t14_err.txt"
$runProc = Start-Process -FilePath $Manager -ArgumentList @("mod", "run", "demo", "--", "--mode=echo") `
    -NoNewWindow -PassThru -RedirectStandardOutput $stdout -RedirectStandardError $stderr
$ready = $false
for ($i = 0; $i -lt 100; $i++) {
    Start-Sleep -Milliseconds 100
    if ((Read-Text $stdout) -match "\[握手\] 成功") { $ready = $true; break }
}
Assert-True $ready "更新前模块处于运行态"
$oldPid = $runProc.Id

$updateOut = & $Manager mod update demo --force-insecure 2>&1 | Out-String
$updateExit = $LASTEXITCODE
Assert-True ($updateExit -eq 0) "update 返回 0"
Assert-True ($updateOut -match "检测到模块正在运行") "更新前先停止模块"
Assert-True ($updateOut -match "已重新启动模块") "更新后自动重启模块"
Assert-True ($null -eq (Get-Process -Id $oldPid -ErrorAction SilentlyContinue)) "旧宿主已退出"
Assert-True ((Read-Text $activeManifest) -match '"1\.1\.0"') "active 已替换为 1.1.0"
$newPid = 0
for ($i = 0; $i -lt 100; $i++) {
    Start-Sleep -Milliseconds 100
    if (Test-Path -LiteralPath $registry) {
        $state = Read-Text $registry
        if ($state -match '"pid"\s*:\s*(\d+)') { $newPid = [int]$Matches[1] }
    }
    if ($newPid -gt 0 -and $null -ne (Get-Process -Id $newPid -ErrorAction SilentlyContinue)) { break }
}
Assert-True ($newPid -gt 0) "重启后重新写入运行态登记"
Assert-True ($null -ne (Get-Process -Id $newPid -ErrorAction SilentlyContinue)) "重启后的宿主进程存活"
if ($newPid -le 0) {
    Write-Host "--- 调试信息 ---"
    Get-ChildItem (Join-Path $work "WebsiteBlocker\manager\modules\demo") -Force -ErrorAction SilentlyContinue |
        Select-Object -ExpandProperty Name
    Write-Host "[registry]"; Read-Text $registry
    Get-CimInstance Win32_Process -Filter "Name='manager.exe'" -ErrorAction SilentlyContinue |
        Select-Object ProcessId, ParentProcessId, CommandLine | Format-Table -AutoSize | Out-String | Write-Host
    Write-Host "[log]"; Read-Text (Join-Path $work "WebsiteBlocker\manager\modules\logs\manager.log")
}

$cleanupOut = & $Manager mod remove demo --force 2>&1 | Out-String
Assert-True ($LASTEXITCODE -eq 0) "清理：移除模块成功"
Remove-Item Env:\WBM_MOD_API_BASE -ErrorAction SilentlyContinue
Stop-Job $mockJob -ErrorAction SilentlyContinue
Remove-Job $mockJob -Force -ErrorAction SilentlyContinue
Write-Host ""

Write-Host ("结果：通过 " + $script:passed + "，失败 " + $script:failed)

# 清理测试数据
$cleanup = [System.IO.Path]::GetFullPath($work)
if (-not [string]::IsNullOrWhiteSpace($cleanup) -and
    $cleanup -ne [System.IO.Path]::GetPathRoot($cleanup)) {
    Remove-Item -LiteralPath $cleanup -Recurse -Force -ErrorAction SilentlyContinue
}

if ($script:failed -gt 0) { exit 1 }
exit 0
