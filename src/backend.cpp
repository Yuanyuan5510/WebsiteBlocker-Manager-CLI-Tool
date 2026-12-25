#include "backend.h"
#include "http.h"
#include "json.h"
#include "util.h"
#include "version.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <iostream>
#include <string>
#include <cwchar>

namespace wbm {
namespace backend {

namespace {

void printInfo(const BackendState& state) {
    std::cout << "  程序路径 : " << narrow(state.exePath)
              << (fileExists(state.exePath) ? "" : "（不存在）") << "\n";
    std::cout << "  应用目录 : " << (state.appPath.empty() ? "(未获取)" : state.appPath) << "\n";
    if (!state.version.empty()) {
        std::cout << "  后端版本 : " << state.version << " (" << state.bitness << " 位)\n";
    } else {
        std::cout << "  后端版本 : (未获取)\n";
    }
    std::cout << "  注册时间 : " << (state.registeredAt.empty() ? "(未知)" : state.registeredAt) << "\n";
    std::cout << "  最近检查 : " << (state.lastCheck.empty() ? "(未检查)" : state.lastCheck) << "\n";
}

// 等待后端服务就绪，返回是否读取到 /api/v1/app
bool waitForBackend(AppInfo& info, int totalMs, int stepMs) {
    int waited = 0;
    while (waited < totalMs) {
        Sleep(static_cast<DWORD>(stepMs));
        waited += stepMs;
        std::cout << ".";
        std::cout.flush();
        if (fetchAppInfo(info)) return true;
    }
    return false;
}

bool resolveExePath(const Status& status, std::wstring& exePath) {
    if (!status.exePath.empty() && status.exeExists) {
        exePath = status.exePath;
        return true;
    }
    if (status.registered && !status.state.exePath.empty() && fileExists(status.state.exePath)) {
        exePath = status.state.exePath;
        return true;
    }
    return false;
}

void saveLiveInfo(BackendState& state, const AppInfo& info) {
    state.appPath = info.appPath;
    state.version = info.version;
    state.bitness = info.bitness;
    state.lastCheck = nowLocalString();
}

} // namespace

std::wstring findBackFilePath() {
    std::wstring dir = joinPath(getAppDataDir(), L"WebsiteBlocker");
    return joinPath(dir, L"Find back.txt");
}

bool fetchAppInfo(AppInfo& info) {
    HttpResult result = httpGet(widen(WBM_BACKEND_APP_URL), 800);
    if (!result.ok || result.status != 200) return false;

    info = AppInfo();
    jsonGetString(result.body, "app_path", info.appPath);
    jsonGetString(result.body, "version", info.version);
    long long bitness = 0;
    if (jsonGetNumber(result.body, "bitness", bitness)) {
        info.bitness = static_cast<int>(bitness);
    }
    return true;
}

Status queryStatus() {
    Status status;
    status.findBackPath = findBackFilePath();
    status.findBackFound = fileExists(status.findBackPath);

    if (status.findBackFound) {
        std::string content;
        if (readFileUtf8(status.findBackPath, content)) {
            std::string line = content;
            size_t nl = line.find_first_of("\r\n");
            if (nl != std::string::npos) line = line.substr(0, nl);
            line = trim(line);
            if (line.size() >= 2 && line.front() == '"' && line.back() == '"') {
                line = line.substr(1, line.size() - 2);
            }
            if (!line.empty()) status.exePath = widen(line);
        }
    }

    status.exeExists = !status.exePath.empty() && fileExists(status.exePath);
    status.registered = loadBackendState(status.state);
    status.running = fetchAppInfo(status.live);
    return status;
}

int cmdStatus() {
    Status status = queryStatus();

    // 定位文件丢失但注册记录可用时，自动修复定位文件
    bool restored = false;
    if (!status.findBackFound && status.registered &&
        !status.state.exePath.empty() && fileExists(status.state.exePath)) {
        ensureDirectory(dirName(status.findBackPath));
        if (writeFileUtf8(status.findBackPath, narrow(status.state.exePath))) {
            status.findBackFound = true;
            status.exePath = status.state.exePath;
            status.exeExists = true;
            restored = true;
        }
    }

    std::cout << "[backend] 网站拦截后端\n";
    std::cout << "  定位文件 : " << narrow(status.findBackPath)
              << (status.findBackFound ? "" : "（缺失）") << "\n";
    if (restored) {
        std::cout << "  自动修复 : 已根据注册记录恢复 Find back.txt\n";
    }

    const bool registeredExeExists =
        status.registered && !status.state.exePath.empty() &&
        fileExists(status.state.exePath);

    if (status.findBackFound && status.exePath.empty()) {
        std::cout << "  安装状态 : 异常（定位文件内容为空）\n";
    } else if (status.findBackFound && !status.exeExists) {
        std::cout << "  安装状态 : 异常（定位文件指向的程序不存在）\n";
        std::cout << "  后端程序 : " << narrow(status.exePath) << "\n";
    } else if (status.findBackFound) {
        std::cout << "  安装状态 : 已安装\n";
        std::cout << "  后端程序 : " << narrow(status.exePath) << "\n";
    } else {
        std::cout << "  安装状态 : 未安装（定位文件缺失）\n";
        if (status.registered && !status.state.exePath.empty()) {
            std::cout << "  注册程序 : " << narrow(status.state.exePath)
                      << (registeredExeExists ? "（存在）" : "（不存在）") << "\n";
        }
    }

    if (!status.registered) {
        if (status.findBackFound && status.exeExists) {
            BackendState state;
            state.exePath = status.exePath;
            state.registeredAt = nowLocalString();
            if (saveBackendState(state)) {
                status.state = state;
                status.registered = true;
                std::cout << "  注册状态 : 已注册（自动注册定位文件中的路径）\n";
            } else {
                std::cout << "  注册状态 : 注册失败（无法写入状态文件）\n";
            }
        } else {
            std::cout << "  注册状态 : 未注册\n";
        }
    } else {
        std::cout << "  注册状态 : 已注册\n";
        std::cout << "  注册程序 : " << narrow(status.state.exePath)
                  << (registeredExeExists ? "（存在）" : "（不存在）") << "\n";
    }

    if (!status.state.appPath.empty()) std::cout << "  应用目录 : " << status.state.appPath << "\n";
    if (!status.state.version.empty()) {
        std::cout << "  后端版本 : " << status.state.version
                  << " (" << status.state.bitness << " 位)\n";
    }
    if (!status.state.registeredAt.empty()) {
        std::cout << "  注册时间 : " << status.state.registeredAt << "\n";
    }

    if (status.running) {
        std::cout << "  运行状态 : 运行中 (版本 " << status.live.version
                  << ", " << status.live.bitness << " 位)\n";
        std::cout << "  服务地址 : " << WBM_BACKEND_BASE << "\n";
        if (status.findBackFound && !status.exePath.empty() &&
            !status.live.appPath.empty() &&
            _wcsicmp(dirName(status.exePath).c_str(),
                     widen(status.live.appPath).c_str()) != 0) {
            std::cout << "  注意     : 运行实例目录与定位文件不一致 -> "
                      << status.live.appPath << "\n";
        }
    } else {
        std::cout << "  运行状态 : 未运行\n";
        if (status.findBackFound && status.exeExists) {
            if (!status.state.hasInfo()) {
                std::cout << "  提示     : 缺少后端信息，运行 \"manager backend activate\" 手动激活并读取\n";
            } else {
                std::cout << "  提示     : 运行 \"manager backend activate\" 激活，或 \"manager backend start\" 启动\n";
            }
        } else if (!status.findBackFound) {
            std::cout << "  处理     : 运行 \"manager backend install\" 重新安装，或启动一次后端生成定位文件\n";
        } else {
            std::cout << "  处理     : 定位文件指向的程序已不存在，运行 \"manager backend install\" 重新安装\n";
        }
    }
    return 0;
}

int cmdRegister() {
    Status status = queryStatus();

    if (!status.findBackFound) {
        std::cout << "[backend] 未安装：未找到 " << narrow(status.findBackPath) << "\n";
        return 2;
    }
    if (status.exePath.empty()) {
        std::cout << "[backend] 注册失败：Find back.txt 内容为空\n";
        return 2;
    }
    if (!status.exeExists) {
        std::cout << "[backend] 注册失败：后端程序不存在 -> " << narrow(status.exePath) << "\n";
        return 2;
    }

    BackendState state = status.registered ? status.state : BackendState();
    bool changed = !state.exePath.empty() && state.exePath != status.exePath;
    state.exePath = status.exePath;
    if (state.registeredAt.empty()) state.registeredAt = nowLocalString();
    if (changed) {
        state.appPath.clear();
        state.version.clear();
        state.bitness = 0;
        state.lastCheck.clear();
    }
    if (status.running) saveLiveInfo(state, status.live);

    if (!saveBackendState(state)) {
        std::cout << "[backend] 注册失败：无法写入状态文件 " << narrow(backendStateFilePath()) << "\n";
        return 1;
    }

    std::cout << "[backend] 注册成功\n";
    printInfo(state);
    if (!state.hasInfo()) {
        std::cout << "  提示     : 运行 \"manager backend activate\" 启动后端并读取信息（需要管理员授权）\n";
    }
    return 0;
}

int cmdInfo() {
    Status status = queryStatus();
    BackendState state;
    if (!loadBackendState(state)) {
        std::cout << "[backend] 尚未注册\n";
        if (!status.findBackFound) {
            std::cout << "  说明 : 未找到 Find back.txt，后端未被标记为已安装\n";
        } else {
            std::cout << "  说明 : 运行 \"manager backend register\" 注册后端\n";
        }
        return 2;
    }

    if (status.running) {
        saveLiveInfo(state, status.live);
        if (state.exePath.empty()) state.exePath = status.exePath;
        saveBackendState(state);
    }

    std::cout << "[backend] 已注册信息\n";
    printInfo(state);
    std::cout << "  运行状态 : " << (status.running ? "运行中" : "未运行") << "\n";

    if (!state.exePath.empty() && !fileExists(state.exePath)) {
        std::cout << "  注册状态 : 失效（注册的程序不存在）\n";
        if (status.findBackFound && status.exeExists) {
            std::cout << "  处理     : 运行 \"manager backend register\" 更新注册路径\n";
        } else {
            std::cout << "  处理     : 运行 \"manager backend install\" 重新安装，或修复 Find back.txt\n";
        }
    }

    if (status.findBackFound && !status.exePath.empty() && status.exePath != state.exePath) {
        std::cout << "  注意     : 定位文件与注册的程序不一致 -> " << narrow(status.exePath) << "\n";
    }
    return 0;
}

int cmdActivate() {
    Status status = queryStatus();

    std::wstring exePath;
    if (!resolveExePath(status, exePath)) {
        if (!status.findBackFound && !status.registered) {
            std::cout << "[backend] 未安装：未找到 " << narrow(status.findBackPath) << "\n";
        } else {
            std::cout << "[backend] 后端程序不可用，请先安装或修复 Find back.txt\n";
        }
        return 2;
    }

    if (status.running) {
        BackendState state = status.registered ? status.state : BackendState();
        state.exePath = exePath;
        if (state.registeredAt.empty()) state.registeredAt = nowLocalString();
        saveLiveInfo(state, status.live);
        saveBackendState(state);

        std::cout << "[backend] 后端已在运行，信息已同步\n";
        printInfo(state);
        std::cout << "  服务地址 : " << WBM_BACKEND_BASE << "\n";
        return 0;
    }

    std::cout << "[backend] 正在请求管理员权限并启动后端...\n";
    std::string error;
    if (!shellExecuteRunas(exePath, L"-start", dirName(exePath), error)) {
        std::cout << "  启动失败：" << error << "\n";
        std::cout << "  可在管理员命令行中手动运行：\n    \"" << narrow(exePath) << "\" -start\n";
        return 1;
    }

    std::cout << "  已发起启动，等待后端就绪";
    AppInfo info;
    if (!waitForBackend(info, 30000, 500)) {
        std::cout << "\n  等待超时（30 秒）\n";
        std::cout << "  可能原因：UAC 授权被取消、端口 16411 被占用或后端启动失败\n";
        std::cout << "  日志位置：%APPDATA%\\WebsiteBlocker\\logs\\website_blocker.log\n";
        return 1;
    }
    std::cout << "\n";

    BackendState state = status.registered ? status.state : BackendState();
    state.exePath = exePath;
    if (state.registeredAt.empty()) state.registeredAt = nowLocalString();
    saveLiveInfo(state, info);
    if (!saveBackendState(state)) {
        std::cout << "  警告：后端已启动，但注册信息写入失败\n";
    }

    std::cout << "[backend] 激活成功\n";
    printInfo(state);
    std::cout << "  服务地址 : " << WBM_BACKEND_BASE << "\n";
    std::cout << "  API 文档 : " << WBM_BACKEND_BASE << "/docs\n";
    return 0;
}

int cmdStart() {
    Status status = queryStatus();

    std::wstring exePath;
    if (!resolveExePath(status, exePath)) {
        if (!status.findBackFound && !status.registered) {
            std::cout << "[backend] 未安装：未找到 " << narrow(status.findBackPath) << "\n";
        } else {
            std::cout << "[backend] 后端程序不可用，请先安装或修复 Find back.txt\n";
        }
        return 2;
    }

    if (status.running) {
        std::cout << "[backend] 后端已在运行 (版本 " << status.live.version
                  << ", " << status.live.bitness << " 位)\n";
        return 0;
    }

    std::cout << "[backend] 正在请求管理员权限并启动后端...\n";
    std::string error;
    if (!shellExecuteRunas(exePath, L"-start", dirName(exePath), error)) {
        std::cout << "  启动失败：" << error << "\n";
        return 1;
    }

    std::cout << "  已发起启动，等待后端就绪";
    AppInfo info;
    if (!waitForBackend(info, 30000, 500)) {
        std::cout << "\n  等待超时（30 秒）\n";
        return 1;
    }
    std::cout << "\n";

    BackendState state = status.registered ? status.state : BackendState();
    state.exePath = exePath;
    if (state.registeredAt.empty()) state.registeredAt = nowLocalString();
    saveLiveInfo(state, info);
    saveBackendState(state);

    std::cout << "[backend] 后端已启动 (版本 " << info.version
              << ", " << info.bitness << " 位)\n";
    return 0;
}

int cmdStop() {
    Status status = queryStatus();
    if (!status.running) {
        std::cout << "[backend] 后端未在运行\n";
        return 0;
    }

    std::cout << "[backend] 正在停止后端...\n";
    HttpResult result = httpPost(widen(WBM_BACKEND_SHUTDOWN_URL), std::string(),
                                 L"application/json", 3000);
    if (result.ok && result.status == 200) {
        std::cout << "  已发送停止指令\n";
    } else if (status.exeExists) {
        std::string error;
        shellExecuteOpen(status.exePath, L"-stop", dirName(status.exePath), error);
        std::cout << "  已通过 -stop 请求停止\n";
    } else {
        std::cout << "  停止失败：" << (result.error.empty() ? "服务无响应" : result.error) << "\n";
        return 1;
    }

    for (int i = 0; i < 15; ++i) {
        Sleep(300);
        AppInfo info;
        if (!fetchAppInfo(info)) {
            std::cout << "  后端已停止\n";
            return 0;
        }
    }

    std::cout << "  停止请求已发送，但服务仍在响应，请检查日志\n";
    return 1;
}

void printHelp() {
    std::cout << "后端命令:\n"
              << "  manager backend status     查看安装 / 注册 / 运行状态\n"
              << "  manager backend register   从 Find back.txt 注册后端路径\n"
              << "  manager backend info       查看已注册的后端信息\n"
              << "  manager backend activate   手动激活：启动后端并读取 /api/v1/app\n"
              << "  manager backend start      启动后端\n"
              << "  manager backend stop       停止后端\n"
              << "  manager backend install    下载并安装后端（调用 pkgmgr）\n"
              << "  manager backend uninstall  卸载后端（调用 pkgmgr）\n"
              << "  manager backend update     更新后端（调用 pkgmgr）\n"
              << "  manager backend install --beta   安装 beta 预览版（GitHub Releases）\n";
}

} // namespace backend
} // namespace wbm
