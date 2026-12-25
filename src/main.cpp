#include "backend.h"
#include "modules.h"
#include "package.h"
#include "state.h"
#include "util.h"
#include "version.h"

#include <iostream>
#include <string>
#include <vector>

namespace {

using wbm::backend::Status;

std::string bitnessText() {
    return std::to_string(static_cast<int>(sizeof(void*) * 8)) + " 位";
}

std::string backendSummary(const Status& status) {
    const bool registeredExe = status.registered && !status.state.exePath.empty() &&
                               wbm::fileExists(status.state.exePath);
    if (status.running) {
        return "运行中  v" + status.live.version + "  " + std::to_string(status.live.bitness) + " 位";
    }
    if (!status.findBackFound) {
        if (registeredExe) return "未登记（Find back.txt 缺失，注册记录有效）";
        return "未安装（未找到 Find back.txt）";
    }
    if (status.exePath.empty() || !status.exeExists) return "异常（定位文件指向的程序不存在）";
    if (status.registered && !status.state.version.empty()) {
        return "已安装  未运行  已注册 v" + status.state.version;
    }
    if (status.registered) return "已安装  未运行  已注册（待激活）";
    return "已安装  未运行  未注册";
}

void printVersion() {
    std::cout << WBM_NAME << " v" WBM_VERSION << " (" << bitnessText() << ")\n";
}

void printHelp() {
    std::cout << WBM_NAME << " v" WBM_VERSION << "\n"
              << "命令端管理器：backend / browser / frontend / manager\n\n"
              << "用法: manager <命令> [子命令]\n\n"
              << "通用命令:\n"
              << "  manager status            查看四个区块的状态总览\n"
              << "  manager version           显示版本\n"
              << "  manager help              显示帮助\n\n";
    wbm::backend::printHelp();
    std::cout << "\n包管理（Rust 组件 pkgmgr.exe）:\n"
              << "  manager package list                          列出已安装的包\n"
              << "  manager package install <包名> [选项]         下载并安装包\n"
              << "  manager package uninstall <包名>              卸载包\n"
              << "  manager package update <包名> [选项]          更新包\n"
              << "  manager package download <url> --out <文件>    仅下载文件\n"
              << "  manager backend install|uninstall|update      等价于 package 对应命令\n"
              << "\n模块管理（GitHub Releases）:\n"
              << "  manager mod list [--json]                     列出已安装/已发现的模块\n"
              << "  manager mod install <名称>[@版本] [--repo owner/repo]\n"
              << "  manager mod update [名称] [--check] [--force]\n"
              << "  manager mod remove <名称>                     卸载模块\n"
              << "  manager mod verify <名称>                     校验模块完整性\n"
              << "  manager mod run <名称> [选项] [-- <参数>]    启动模块（Job + 管道 IPC + 崩溃重启）\n"
              << "  manager mod state dump                        输出模块状态\n"
              << "  使用 \"manager mod help\" 查看模块管理详细说明\n"
              << "\n其他区块:\n"
              << "  manager browser status    浏览器区块（0.0.1 预留）\n"
              << "  manager frontend status   前端区块（0.0.1 预留）\n"
              << "  manager manager           查看管理器自身信息\n";
}

void printOverview() {
    std::cout << WBM_NAME << " v" WBM_VERSION << "\n";
    std::cout << "========================================\n";

    std::cout << "[manager ] 可用    当前程序 v" WBM_VERSION " (" << bitnessText() << ")\n";

    Status status = wbm::backend::queryStatus();
    std::cout << "[backend ] " << backendSummary(status) << "\n";

    std::cout << "[browser ] 预留    v" WBM_VERSION " 暂不可用\n";
    std::cout << "[frontend] 预留    v" WBM_VERSION " 暂不可用\n";
    std::cout << "========================================\n";

    if (!status.findBackFound) {
        const bool registeredExe = status.registered && !status.state.exePath.empty() &&
                                   wbm::fileExists(status.state.exePath);
        if (registeredExe) {
            std::cout << "提示: Find back.txt 缺失但注册记录有效，运行 \"manager backend status\" 自动修复\n";
        } else {
            std::cout << "提示: 后端未安装（未找到 " << wbm::narrow(status.findBackPath) << "）\n";
        }
    } else if (status.running) {
        std::cout << "提示: 后端运行中，API 文档 " << WBM_BACKEND_BASE << "/docs\n";
    } else if (!status.registered || !status.state.hasInfo()) {
        std::cout << "提示: 运行 \"manager backend activate\" 手动激活后端并读取信息\n";
    } else {
        std::cout << "提示: 运行 \"manager backend activate\" 激活后端\n";
    }
}

void printManagerInfo() {
    std::cout << "[manager] " << WBM_NAME << "\n";
    std::cout << "  版本     : " << WBM_VERSION << " (" << bitnessText() << ")\n";
    std::cout << "  程序目录 : " << wbm::narrow(wbm::getExeDir()) << "\n";
    std::cout << "  状态文件 : " << wbm::narrow(wbm::backendStateFilePath()) << "\n";
    std::cout << "  可用区块 : backend\n";
    std::cout << "  预留区块 : browser, frontend\n";
}

void printReserved(const std::string& block) {
    std::string title = (block == "browser") ? "浏览器区块" : "前端区块";
    std::cout << "[" << block << "] " << title << "\n";
    std::cout << "  状态 : 预留\n";
    std::cout << "  说明 : " << WBM_NAME << " v" WBM_VERSION " 当前仅 backend 区块可用\n";
}

} // namespace

int main(int argc, char** argv) {
    wbm::initConsoleUtf8();

    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.push_back(argv[i]);

    if (args.empty()) {
        printHelp();
        return 0;
    }

    const std::string& command = args[0];
    const std::string subcommand = args.size() > 1 ? args[1] : std::string();

    if (command == "help" || command == "-h" || command == "--help") {
        printHelp();
        return 0;
    }
    if (command == "version" || command == "-v" || command == "--version") {
        printVersion();
        return 0;
    }
    if (command == "status") {
        printOverview();
        return 0;
    }
    if (command == "manager" || command == "self") {
        if (subcommand.empty() || subcommand == "status" || subcommand == "info") {
            printManagerInfo();
            return 0;
        }
        std::cout << "未知的 manager 子命令: " << subcommand << "\n";
        return 1;
    }
    if (command == "backend") {
        if (subcommand.empty() || subcommand == "help" || subcommand == "-h") {
            wbm::backend::printHelp();
            return 0;
        }
        if (subcommand == "status") return wbm::backend::cmdStatus();
        if (subcommand == "register") return wbm::backend::cmdRegister();
        if (subcommand == "install" || subcommand == "uninstall" ||
            subcommand == "update" || subcommand == "upgrade") {
            std::vector<std::string> rest(args.begin() + 2, args.end());
            return wbm::pkg::cmdBackendPackage(subcommand, rest);
        }
        if (subcommand == "info") return wbm::backend::cmdInfo();
        if (subcommand == "activate" || subcommand == "active") return wbm::backend::cmdActivate();
        if (subcommand == "start") return wbm::backend::cmdStart();
        if (subcommand == "stop") return wbm::backend::cmdStop();

        std::cout << "未知的 backend 子命令: " << subcommand << "\n\n";
        wbm::backend::printHelp();
        return 1;
    }
    if (command == "package" || command == "pkg") {
        std::vector<std::string> rest(args.begin() + 1, args.end());
        return wbm::pkg::cmdPackage(rest);
    }
    if (command == "mod" || command == "module") {
        std::vector<std::string> rest(args.begin() + 1, args.end());
        return wbm::mods::dispatch(rest);
    }
    if (command == "browser") {
        printReserved("browser");
        return 0;
    }
    if (command == "frontend") {
        printReserved("frontend");
        return 0;
    }

    std::cout << "未知命令: " << command << "\n\n";
    printHelp();
    return 1;
}
