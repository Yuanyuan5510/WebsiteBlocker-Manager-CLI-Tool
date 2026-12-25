# WebsiteBlocker Manager CLI Tool

Windows 上的网站拦截器模块管理 CLI：用一条命令安装、更新、启动、停止第三方应用包（模块），并在进程崩溃时自动重启、被强杀时连带清理全部子孙进程。

- `manager.exe` —— 宿主 CLI（C++17，无第三方依赖）
- `pkgmgr.exe` —— 包管理器（Rust，负责从 GitHub Releases 下载与校验）

## 功能

| 能力 | 说明 |
|---|---|
| 模块发现 | 扫描 `%LOCALAPPDATA%\WebsiteBlocker\manager\modules\`，解压即被发现 |
| 安装 / 更新 / 卸载 | 从 GitHub Releases 拉取 zip，sha256 校验，staging → 原子切换 `active` |
| 运行托管 | Job Object + 命名管道 IPC，宿主死亡时不留下孤儿进程 |
| 崩溃自动重启 | 默认 3 次 / 5 分钟窗口 / 1 秒间隔，超限禁用并上报 `5003` |
| 平滑更新 | 运行中先优雅停止，替换后按原参数重启 |
| 完整性校验 | `manifest.json` + 入口文件内容哈希基线，`mod verify` 比对 |
| 后端联动 | `backend status/register/install/...`，通过 `Find back.txt` 定位后端 |

## 快速开始

```powershell
# 查看已安装/已发现的模块
manager mod list

# 从 GitHub Releases 安装（模块名 → 仓库映射见 modules.json）
manager mod install demo
manager mod install demo@1.2.0 --repo owner/repo

# 运行、停止、更新、卸载
manager mod run demo -- --mode=once
manager mod update demo
manager mod remove demo

# 完整性校验与诊断
manager mod verify demo
manager mod state dump
```

运行参数：`--restart <N>` / `--no-restart`、`--restart-delay <毫秒>`、`--restart-window <秒>`，`--` 之后透传给模块。

## 下载

从 [Releases](https://github.com/Yuanyuan5510/WebsiteBlocker-Manager-CLI-Tool/releases) 获取，每个 zip 都含 `manager.exe`、`pkgmgr.exe`、`LICENSE` 与 `docs/module-integration.md`：

| 包 | 编译器 | 配置 |
|---|---|---|
| `*-win-x64-msvc.zip` | MSVC（Visual Studio 2022 生成器） | Release |
| `*-win-x64-msvc-ninja.zip` | MSVC（Ninja + vcvars） | Release |
| `*-win-x64-mingw-gcc.zip` | MinGW-w64 GCC 15（UCRT64） | Release，静态链接 |
| `*-win-x64-mingw-clang.zip` | MinGW-w64 Clang（UCRT64） | Release，静态链接 |
| `*-win-x64-all.zip` | 上面四套 exe 合集 | — |

所有 exe 均内嵌图标（`RT_GROUP_ICON`）与 `VERSIONINFO`，CI 会逐字段校验。

## 本地构建

```powershell
# 方式一：脚本直调 MinGW（g++ 或 clang++）
./build.ps1 -Compiler g++ -Output manager.exe

# 方式二：CMake
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release

# 包管理器
cd pkg
cargo build --release
```

要求：Windows 10+、C++17 编译器（MSVC 2019+ / GCC 11+ / Clang 12+）、可选 Rust 1.98.1。

## 测试

```powershell
./tests/build_tests.ps1
./tests/m2_tests.ps1
```

覆盖 Job 连带清理、管道握手与帧协议、超大帧防护、崩溃判定、自动重启与超限禁用、跨进程优雅停止、停→换→启联动，共 64 项断言。

## CI

GitHub Actions 矩阵（[build.yml](.github/workflows/build.yml)）：

- 编译器：MSVC、MinGW-w64 GCC、MinGW-w64 Clang
- 构建方式：CMake（VS2022 生成器 / Ninja / MinGW Ninja）与 `build.ps1` 直调
- Rust：`x86_64-pc-windows-msvc`、`x86_64-pc-windows-gnu`，含 `rustfmt --check` 与 `clippy -D warnings`
- 每次构建都校验图标与版本信息，打包 zip 并上传 artifact；推送 `v*` tag 自动发布 Release

## 目录结构

```
.
├─ src/                 宿主源码（模块管理、IPC、运行时、后端联动）
├─ tests/               stub 模块与验收测试
├─ pkg/                 pkgmgr（Rust）
├─ docs/                文档
│  └─ module-integration.md   应用包（模块）对接指南
├─ scripts/             构建辅助脚本
├─ CMakeLists.txt
└─ build.ps1
```

## 模块开发

想接入自己的应用包，见 [应用包（模块）对接指南](docs/module-integration.md)：包结构、`manifest.json` 字段、IPC 帧协议、发布与完整性校验、错误码与验收清单。

## License

GPL-3.0，见 [LICENSE](LICENSE)。
