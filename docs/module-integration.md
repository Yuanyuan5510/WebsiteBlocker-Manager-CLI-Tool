# 应用包（模块）对接指南

面向想把第三方应用接入 **WebsiteBlocker Manager（manager.exe）** 的开发者。读完可以做到：写一个可被 `manager mod install` 安装、被 `mod run` 托管运行、崩溃可自动重启、更新可平滑替换的应用包。

- 宿主：`manager.exe`（C++17，Windows-only）
- 宿主 ABI 版本：`1`（`manifest.abiVersion` 必须等于它）
- 数据目录：`%LOCALAPPDATA%\WebsiteBlocker\manager\`
  - `modules\` 模块根目录
  - `modules\logs\manager.log` 宿主日志
  - `modules\cache\releases|assets` Release 元数据与资产缓存
  - `modules\.state.json` 全局状态（宿主维护，勿手改）

---

## 1. 五分钟最小可用包

### 1.1 目录结构

```
demo\
└─ active\
   ├─ manifest.json
   └─ demo.exe          ← manifest.entry 指向它
```

宿主只认 `active\` 这一层，压缩包内**根目录内容就是 `active\` 的内容**（包内不要自带 `active` 目录层级）。

### 1.2 manifest.json

```json
{
  "schemaVersion": 1,
  "name": "demo",
  "version": "1.0.0",
  "abiVersion": 1,
  "entry": "demo.exe",
  "console": false
}
```

### 1.3 最小模块代码要点

模块是一个普通 Windows 控制台程序，只需要：

1. 从命令行取 `--pipe=<管道名>`；
2. `CreateFileW` 连上管道；
3. 收发帧（见第 5 节）。

```cpp
// demo.cpp —— 最小骨架（省略错误处理）
#include <windows.h>
#include <string>

int main(int argc, char** argv) {
    std::wstring pipeName;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        auto pos = arg.find("--pipe=");
        if (pos == 0) pipeName.assign(arg.begin() + pos + 7, arg.end());
    }
    if (pipeName.empty()) return 2;

    // 管道可能尚未就绪，重试连接；--pipe= 给的是完整管道名（含 \\.\pipe\ 前缀）
    HANDLE pipe = INVALID_HANDLE_VALUE;
    for (int i = 0; i < 100 && pipe == INVALID_HANDLE_VALUE; ++i) {
        pipe = CreateFileW(pipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                           OPEN_EXISTING, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) Sleep(100);
    }
    if (pipe == INVALID_HANDLE_VALUE) return 3;

    // 之后按第 5 节收发帧：读请求 0x01 → 回响应 0x02；收到 0x04 回 0x04；收到 0x05 退出 0
    // ...
    return 0;
}
```

### 1.4 本地验证

```powershell
# 宿主会扫描 modules 目录，把包解压进去即可被发现（发现即纳入）
manager mod list
manager mod run demo -- --mode=once      # 冒烟：能握手、能响应、能退出
manager mod verify demo                  # 内容基线校验
```

---

## 2. 包结构与命名

| 约束 | 说明 |
|---|---|
| 模块名 | 必须匹配 `[a-z0-9][a-z0-9-_]*`，且 **等于目录名**，否则不识别（1002） |
| 入口 | `manifest.entry` 必须是 `active\` 内的**相对路径**且以 `.exe` 结尾，不允许 `..` 越界 |
| manifest | 必须位于 `active\manifest.json`，缺失 = 1001 |
| 附加文件 | 任意（DLL/资源/配置），但必须能被 Job 清理、不写系统目录 |
| 不推荐 | 自带安装程序、注册服务、写 `Program Files`、启动子进程常驻 |

宿主对目录的判定顺序（[scanModules]）：目录存在 → `active\manifest.json` 可解析 → `name` 与目录名一致 → 入口文件存在 → ABI 一致。前四步任一失败即“未识别”，`mod list` 会打印原因码。

---

## 3. manifest.json 字段表

| 字段 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `schemaVersion` | int | 是 | 固定 `1`，其他值报 1002 |
| `name` | string | 是 | 模块名，需与目录名一致 |
| `version` | string | 是 | 合法 semver（`1.0.0`、`2.1.0-beta.1`），非法报 1002 |
| `abiVersion` | int | 是 | 必须是 `1`；不等于宿主时 `mod list` 标“ABI 不兼容”，安装被拒（2003，`--force` 可越过） |
| `entry` | string | 是 | 相对 `active\` 的 exe 路径，如 `bin\demo.exe` |
| `console` | bool | 否 | `true` 时宿主保留模块控制台窗口（调试用），默认 `false` |
| `checksum` | string | 否 | 预留字段，格式 `sha256:<64 位十六进制>`；当前仅做格式校验，安装完整性以 GitHub digest + 内容基线为准 |
| `dependencies` | object | 否 | `{"模块名": "^1.0.0"}`，约束语法为 semver 区间；当前仅解析校验，**依赖自动安装尚未实现**（见第 12 节） |

完整示例：

```json
{
  "schemaVersion": 1,
  "name": "demo",
  "version": "1.2.0",
  "abiVersion": 1,
  "entry": "bin\\demo.exe",
  "console": false,
  "checksum": "sha256:9f2c...e1",
  "dependencies": { "core": "^1.0.0" }
}
```

---

## 4. 生命周期与宿主契约

### 4.1 启停流程

```
宿主                                 模块进程
 │ 建命名管道（\\.\pipe\WebsiteBlocker\<name>\<guid>）
 │ CreateProcess(CREATE_SUSPENDED)
 │ AssignProcessToJobObject
 │ ResumeThread  ──────────────────▶  启动，解析 --pipe=
 │                                    CreateFileW 连接管道
 │ ◀──────────── 握手完成（首个可读帧/连接成功）
 │ ── 请求 0x01 ──────────────────▶
 │ ◀──────────── 响应 0x02 ────────
 │ ── 心跳 0x04（每 15s）─────────▶
 │ ◀──────────── 心跳 0x04 ────────
 │ ── 关闭 0x05 {"timeoutMs":5000} ▶
 │                                    自行收尾后退出 0
 │ 5s 内未退出 → TerminateJobObject
```

### 4.2 必须遵守的进程约束

| 约束 | 原因 |
|---|---|
| 进程放在宿主 Job 中运行 | 宿主被强杀时模块与所有子孙进程会被内核连带清理 |
| `KILL_ON_JOB_CLOSE` + `DIE_ON_UNHANDLED_EXCEPTION` | 未捕获异常直接终止，不弹崩溃对话框 |
| 不要主动 `FreeConsole` 后自我分离 / `CreateProcess(DETACHED_PROCESS)` 逃逸 Job | 逃逸的进程不再受托管，`mod remove/update` 无法清理 |
| 建议单实例、无长驻子进程 | 子进程会被 Job 连带终止，长驻子进程会拖住停止流程 |

### 4.3 时间常量（超时即报错）

| 行为 | 时限 | 失败结果 |
|---|---|---|
| 管道握手 | 10 s | `5002` |
| 宿主动心跳间隔 | 15 s | — |
| 模块无心跳判定挂起 | 30 s | `5002`（Hung） |
| 收到 SHUTDOWN 后自行退出 | 5 s | 超时 `TerminateJobObject`，记为主动停止 |
| 帧长度上限 | 8 MiB | 超限断开，`5002` |

### 4.4 退出码语义

| 情况 | 宿主判定 |
|---|---|
| 退出码 `0` | 正常退出（`Exited`），**不触发自动重启** |
| 退出码非 `0` | 崩溃 `5003`，进入重启策略 |
| 宿主主动停止（Ctrl+C / 跨进程停止 / 更新前停止） | `Stopped`，不算崩溃、不重启 |
| 握手超时 / 帧异常 / 心跳丢失 | `5002`，不记为崩溃 |

### 4.5 崩溃自动重启（宿主侧策略，模块无需实现）

| 参数 | 默认 | `mod run` 选项 |
|---|---|---|
| 窗口内最大重启次数 | 3（0 = 关闭） | `--restart <N>` / `--no-restart` |
| 统计窗口 | 300 s | `--restart-window <秒>` |
| 每次重启前等待 | 1000 ms | `--restart-delay <毫秒>` |

窗口内次数用尽 → 模块被禁用并上报 `5003`（`RestartExhausted`），不会无限重启。模块应当把“可恢复故障”与“不可恢复故障”区分开：能自愈的就地重试，真正不可用时以非 0 退出码退出，把重启决策留给宿主。

---

## 5. IPC 协议

### 5.1 管道

- 名称：`\\.\pipe\WebsiteBlocker\<模块名>\<sessionGuid>`；宿主通过 `--pipe=<完整管道名>` 传入（**已包含** `\\.\pipe\` 前缀，直接交给 `CreateFileW`，不要再拼一次）
- 单一连接、双工、消息按帧切分（不要依赖 `ReadFile` 一次读到完整帧）
- 连接失败要重试（宿主先建管道再拉起进程，通常就绪；仍建议最多重试 ~10 s）

### 5.2 帧格式（小端）

```c
struct FrameHeader {   // 5 字节，紧凑排列
    uint32_t length;   // payload 字节数（不含帧头）
    uint8_t  type;     // 帧类型
};
```

`length > 8 MiB` → 宿主直接断开（5002）。

### 5.3 帧类型与 payload（均为 UTF-8 JSON）

| 类型 | 方向 | payload |
|---|---|---|
| `0x01` 请求 | 宿主 → 模块 | `{"id":"<uuid>","method":"<string>","params":{...}}` |
| `0x02` 响应 | 模块 → 宿主 | `{"id":"<uuid>","ok":true,"result":{...}}` 或 `{"id":"<uuid>","ok":false,"error":{"code":<int>,"message":"..."}}` |
| `0x03` 事件 | 模块 → 宿主 | `{"event":"<string>","data":{...}}` |
| `0x04` 心跳 | 双向 | 空 payload；宿主每 15 s 发一次，模块**必须原样回 0x04** |
| `0x05` 关闭 | 宿主 → 模块 | `{"timeoutMs":5000}`，要求优雅退出 |

规则：

- `id` 在 payload 里（不占帧头），响应必须**原样带回同一个 id**；宿主按 id 匹配响应
- 未知 `method` 请回 `ok:false`，`error.code` 自定义（建议 ≥ 10000 避开宿主错误码段）
- 事件（`0x03`）随时可发，宿主只记录不阻塞

### 5.4 示例

```jsonc
// 宿主 → 模块
{"id":"6f1c...","method":"ping","params":{}}
// 模块 → 宿主
{"id":"6f1c...","ok":true,"result":{"pong":true}}
```

```jsonc
// 模块主动上报
{"event":"progress","data":{"percent":42}}
```

### 5.5 收到 SHUTDOWN 的推荐做法

1. 停止接收新请求；
2. 刷盘 / 保存状态（≤ 5 s）；
3. `exit(0)`。

超时会被 `TerminateJobObject` 强杀，可能留下脏状态。

---

## 6. 打包与发布（GitHub Releases）

### 6.1 资产

- 必须提供 **`.zip`** 资产，zip 根目录 = `active\` 的内容（`manifest.json` 在 zip 根）
- 资产名建议含版本号：`demo-1.2.0-win-x64.zip`
- 宿主选择资产的顺序：`modules.json` 的 `assetPattern` 精确名 → 资产名包含目标版本号 → 任意第一个 `.zip`

### 6.2 完整性校验

| 优先级 | 来源 | 说明 |
|---|---|---|
| 1 | GitHub Release 资产的 `digest`（`sha256:...`） | 宿主自动使用 |
| 2 | `--sha256 <hex>` | digest 缺失时手动指定 |
| 3 | `--force-insecure` | 跳过校验（不建议） |

另外每条记录还有 **内容基线哈希**：`manifest.json` 与入口文件按“长度前缀 + 内容”拼接后的 SHA-256，写入 `.state.json`，供 `mod verify` 检测本地篡改。

### 6.3 modules.json（名称 → 仓库映射）

搜索顺序：`manager.exe 所在目录` → `数据根目录`（`%LOCALAPPDATA%\WebsiteBlocker\manager`） → `modules\`。

```json
{
  "modules": {
    "demo": { "repo": "your-org/demo", "assetPattern": "demo-1.2.0-win-x64.zip" }
  }
}
```

- 有映射：`manager mod install demo` 直接用
- 无映射：`manager mod install demo --repo your-org/demo`
- `assetPattern` 留空时走 6.1 的自动选择

### 6.4 版本与升级规则

- `version` 用 semver；Release tag 建议 `v1.2.0`
- 默认**不允许降级**：目标版本低于已装版本报 `2001`，需要 `--force`
- `update` 会先在运行中优雅停止模块，替换 `active` 后按**原参数**自动重启
- 不指定版本时，宿主只考虑**非 draft、非 prerelease 且为稳定版**的 Release；预览版需显式 `mod install demo@1.2.0-beta.1`（显式版本只跳过 draft）

### 6.5 环境变量

| 变量 | 作用 |
|---|---|
| `GITHUB_TOKEN` | 提高 GitHub API 配额，避免 403 限流 |
| `WBM_MOD_API_BASE` | 覆盖 GitHub API 基址（企业代理 / 测试用假服务） |

---

## 7. 安装 / 更新 / 卸载 / 校验

### 7.1 install 执行顺序

1. 解析名称与版本，校验名字合法（1002）
2. 解析仓库：`--repo` > `modules.json` > `state.json` 记录（缺失报 3002）
3. 拉取 Releases（失败 3001），选出目标 Release（3002）
4. 选定 zip 资产（3002），下载并按 sha256 校验（3003），命中缓存则复用
5. 解压到 `staging`，校验 `manifest.name/version/entry`（1002/1001），校验 ABI（2003）
6. 计算内容基线哈希（1001）
7. 检测运行中实例 → 跨进程优雅停止（失败 4001，需 `--force`）
8. `swapActive` 原子替换 `active`（旧目录暂存为 `previous`，失败 4003）
9. 写 `.state.json`；写失败则回滚 `active`（6002）

目录布局（一个模块）：

```
modules\demo\
├─ active\        ← 当前生效版本（manifest.json + entry）
├─ previous\      ← 替换瞬间的旧版本（成功后清理）
├─ staging\       ← 下载解压临时区（失败即清理）
└─ .runtime.json  ← 仅 mod run 期间存在
```

### 7.2 常用命令

```powershell
manager mod list [--json]
manager mod install demo@1.2.0 [--repo owner/repo] [--sha256 hex] [--force]
manager mod update [demo] [--check] [--force]
manager mod remove demo [--force]          # 运行中会先停止
manager mod verify demo                   # 与基线比对，输出内容哈希
manager mod run demo [--restart N] [-- <模块参数>]
manager mod state dump                    # 全局状态 JSON（含 modulesDir）
```

### 7.3 verify 做什么

- 重新计算 `manifest.json` + 入口文件的内容哈希
- 与 `.state.json` 记录的基线比对：一致 → 通过；不一致 → 报告“内容哈希不一致”并给出基线与当前值
- 无基线（例如手工放入的模块首次扫描失败）会提示“无基线”

---

## 8. 运行态与跨进程停止

`mod run` 运行期间会写 `modules\<name>\.runtime.json`：

```json
{
  "schemaVersion": 1,
  "pid": 12345,
  "event": "Local\\WebsiteBlocker.manager.stop.demo",
  "startedAt": "2026-12-25T12:00:00Z",
  "args": ["--mode=echo"]
}
```

- 其它命令（install/update/remove）读取该文件，`OpenEvent + SetEvent` 触发宿主优雅停止
- 若事件打不开，宿主等待 12 s；仍未退出且未加 `--force` → `4001`
- 进程已死但 `.runtime.json` 残留 → 自动清理
- `args` 用于更新后**按原参数重启**

模块本身无需关心该机制，宿主会通过 SHUTDOWN 帧通知你退出。

---

## 9. 错误码表

| 段 | 码 | 含义 |
|---|---|---|
| 模块识别 | `1001` | manifest 缺失/不可读、入口文件不存在、内容哈希读取失败 |
| | `1002` | manifest 非法（JSON、schemaVersion、name、version、entry、checksum、依赖约束、ABI 字段类型） |
| 版本/兼容 | `2001` | 目标版本低于已装版本（降级需 `--force`）；无更新可用 |
| | `2003` | ABI 不兼容（`--force` 可越过） |
| 获取层 | `3001` | 拉取 Release 失败（网络/API） |
| | `3002` | 无合适 Release / 无 zip 资产 / 仓库无法解析 |
| | `3003` | 资产 sha256 校验失败或缺失 |
| 安装执行 | `4001` | 模块仍在运行且未响应停止请求（需 `--force`） |
| | `4002` | 解压失败 |
| | `4003` | `active` 替换失败 / staging 目录创建失败 |
| 运行时 | `5001` | Job 创建或进程启动失败 |
| | `5002` | 握手超时、帧异常（含超 8 MiB）、心跳缺失、管道异常 |
| | `5003` | 模块异常退出（含退出码 / SEH 码），重启超限 |
| 宿主内部 | `6001` | 事务锁等待超时、模块目录创建失败 |
| | `6002` | `state.json` 读写损坏、状态落盘失败 |

---

## 10. 对接检查清单

- [ ] 目录名 = `manifest.name`，匹配 `[a-z0-9][a-z0-9-_]*`
- [ ] `schemaVersion=1`、`abiVersion=1`、`version` 为合法 semver
- [ ] `entry` 是 `active\` 内相对路径且以 `.exe` 结尾
- [ ] 解析 `--pipe=` 并能重试连接命名管道
- [ ] 正确切帧（不假设一次 `ReadFile` 收到完整帧），`length ≤ 8 MiB`
- [ ] 响应原样回传请求 `id`
- [ ] 收到 `0x04` 立即回 `0x04`
- [ ] 收到 `0x05` 在 5 s 内自行退出，退出码 0
- [ ] 正常结束走退出码 0；致命故障用非 0（便于宿主重启/禁用）
- [ ] 不逃逸 Job（不自我分离、不常驻子进程）
- [ ] zip 根目录即 `active` 内容，资产名带版本号
- [ ] 发布时确认 GitHub 提供 `digest`，否则文档里写清 `--sha256`
- [ ] 本地跑通 `mod list / run / verify / install / update / remove`

---

## 11. 参考实现与调试

`tests/stub_module.cpp` 是宿主自带的示例模块，覆盖全部协议分支，可直接作为模板：

| 参数 | 行为 |
|---|---|
| `--mode=once` | 握手 → 响应一次 → 退出 0 |
| `--mode=echo` | 常驻，响应请求与心跳，收到 SHUTDOWN 退出 0 |
| `--mode=crash` | 连上管道后 `ExitProcess(1)` |
| `--mode=crash-once` | 首次崩溃（退出码 7），之后正常（验证自动重启恢复） |
| `--mode=seh` | 触发访问违例 `0xC0000005` |
| `--mode=exit0` | 正常退出，验证不触发重启 |
| `--mode=noconnect` | 不连管道（验证 10 s 握手超时 5002） |
| `--mode=hugeframe` | 发送 `length=0xFFFFFFFF`（验证超大帧防护） |
| `--mode=grandchild` | 派生子进程后常驻（验证 Job 连带清理） |
| `--mode=hang` | 不读不写（验证心跳超时） |
| `--mode=sleep` | 睡眠 60 s（供 grandchild 使用） |

调试建议：

- 看宿主日志：`%LOCALAPPDATA%\WebsiteBlocker\manager\modules\logs\manager.log`
- 看全局状态：`manager mod state dump`
- 本地假 Releases：设置 `WBM_MOD_API_BASE` 指向自建服务，配合 `--repo`
- 断言式验收：`tests/m2_tests.ps1`（Job、IPC、崩溃重启、停-换-启 共 64 项断言）

---

## 12. 已知限制

| 限制 | 现状 |
|---|---|
| `dependencies` 依赖求交 | 仅解析与校验，**不做依赖安装/拓扑排序/循环检测**（M3 待实现）；请把依赖打包进自己的 zip |
| `manifest.checksum` | 仅格式校验，未参与安装判定（以资产 digest + 内容基线为准） |
| 平台 | 仅 Windows（win32 线程模型、Job Object、命名管道） |
| 单实例 | 同一模块名不支持多实例并行托管 |
| 32/64 位 | 建议模块位数与 `manager.exe` 一致（当前 CI 产物为 x64） |
