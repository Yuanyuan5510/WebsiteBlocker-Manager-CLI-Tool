#pragma once

#include <string>

namespace wbm {

struct BackendState {
    std::wstring exePath;   // 后端可执行文件路径
    std::string appPath;    // /api/v1/app 返回的应用目录
    std::string version;    // 后端版本
    int bitness = 0;        // 32 / 64
    std::string registeredAt;
    std::string lastCheck;

    bool hasInfo() const { return !appPath.empty() || !version.empty() || bitness != 0; }
};

// 管理器状态文件：%APPDATA%\WebsiteBlocker\manager\backend.ini
std::wstring backendStateFilePath();
bool loadBackendState(BackendState& state);
bool saveBackendState(const BackendState& state);

} // namespace wbm
