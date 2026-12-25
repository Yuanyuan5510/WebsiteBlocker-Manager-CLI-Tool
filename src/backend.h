#pragma once

#include <string>

#include "state.h"

namespace wbm {
namespace backend {

struct AppInfo {
    std::string appPath;
    std::string version;
    int bitness = 0;
};

struct Status {
    bool findBackFound = false;   // Find back.txt 是否存在
    std::wstring findBackPath;    // Find back.txt 完整路径
    std::wstring exePath;         // 定位文件中记录的后端 exe
    bool exeExists = false;
    bool registered = false;      // 管理器是否已注册后端
    BackendState state;           // 已注册的信息
    bool running = false;         // 后端服务是否在运行
    AppInfo live;                 // 实时读取的 /api/v1/app 信息
};

std::wstring findBackFilePath();
bool fetchAppInfo(AppInfo& info);
Status queryStatus();

int cmdStatus();
int cmdRegister();
int cmdInfo();
int cmdActivate();
int cmdStart();
int cmdStop();
void printHelp();

} // namespace backend
} // namespace wbm
