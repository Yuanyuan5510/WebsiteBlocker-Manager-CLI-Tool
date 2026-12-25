// M2 stub 模块：实现模块作者契约（可直接作为第三方模块参考）
//
// 用法：stub_module.exe --pipe=<管道名> [--mode=<模式>]
// 模式：
//   once        连管道 → 响应一次请求 → 退出 0
//   echo        连管道 → 持续响应请求 / 心跳，收到 SHUTDOWN 后退出 0（默认）
//   crash       连管道后 ExitProcess(1)
//   crash-once  首次运行崩溃（退出码 7），之后正常 echo（验证自动重启恢复）
//   seh         连管道后触发访问违例（0xC0000005）
//   exit0       连管道后 ExitProcess(0)
//   noconnect   不连管道，睡眠 20 秒后退出 0（验证握手超时）
//   hugeframe   连管道后发送 length=0xFFFFFFFF 的帧（验证超大帧防护）
//   grandchild  派生一个子进程后再以 echo 模式常驻（验证 Job 连带清理）
//   hang        连管道后不读不写（验证心跳超时）
//   sleep       不连管道，睡眠 60 秒（供 grandchild 模式使用）

#include "../src/ipc_protocol.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdio>
#include <string>
#include <vector>

namespace {

bool readExact(HANDLE pipe, void* buffer, size_t length) {
    auto* cursor = static_cast<unsigned char*>(buffer);
    while (length > 0) {
        DWORD got = 0;
        if (!ReadFile(pipe, cursor, static_cast<DWORD>(length), &got, nullptr) || got == 0) {
            return false;
        }
        cursor += got;
        length -= got;
    }
    return true;
}

bool writeExact(HANDLE pipe, const void* buffer, size_t length) {
    auto* cursor = static_cast<const unsigned char*>(buffer);
    while (length > 0) {
        DWORD put = 0;
        if (!WriteFile(pipe, cursor, static_cast<DWORD>(length), &put, nullptr)) return false;
        cursor += put;
        length -= put;
    }
    return true;
}

bool readFrame(HANDLE pipe, unsigned char& type, std::string& payload) {
    wbm::ipc::FrameHeader header{};
    if (!readExact(pipe, &header, sizeof(header))) return false;
    if (header.length > wbm::ipc::kMaxFrameLength) return false;
    payload.resize(header.length);
    if (header.length != 0 && !readExact(pipe, &payload[0], header.length)) return false;
    type = header.type;
    return true;
}

bool writeFrame(HANDLE pipe, unsigned char type, const std::string& payload) {
    wbm::ipc::FrameHeader header{static_cast<uint32_t>(payload.size()), type};
    return writeExact(pipe, &header, sizeof(header)) &&
           (payload.empty() || writeExact(pipe, payload.data(), payload.size()));
}

// 极简字段提取（仅用于示例，生产模块请用完整 JSON 库）
std::string extractString(const std::string& json, const char* key) {
    const std::string pattern = std::string("\"") + key + "\"";
    size_t pos = json.find(pattern);
    if (pos == std::string::npos) return std::string();
    pos = json.find(':', pos + pattern.size());
    if (pos == std::string::npos) return std::string();
    ++pos;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) ++pos;
    if (pos >= json.size() || json[pos] != '"') return std::string();
    ++pos;
    std::string out;
    while (pos < json.size() && json[pos] != '"') {
        if (json[pos] == '\\' && pos + 1 < json.size()) ++pos;
        out.push_back(json[pos]);
        ++pos;
    }
    return out;
}

bool connectPipe(const std::string& name, HANDLE& out) {
    const std::wstring wide(name.begin(), name.end());
    for (int attempt = 0; attempt < 100; ++attempt) {
        HANDLE pipe = CreateFileW(wide.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                  OPEN_EXISTING, 0, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) {
            out = pipe;
            return true;
        }
        Sleep(50);
    }
    return false;
}

unsigned long spawnChild() {
    wchar_t path[MAX_PATH] = {0};
    const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (length == 0) return 0;
    std::wstring self(path, length);
    std::wstring command = L"\"" + self + L"\" --mode=sleep --pipe=none";
    std::vector<wchar_t> buffer(command.begin(), command.end());
    buffer.push_back(L'\0');

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(self.c_str(), buffer.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &startup, &info)) {
        return 0;
    }
    CloseHandle(info.hThread);
    CloseHandle(info.hProcess);
    return info.dwProcessId;
}

bool fileExists(const wchar_t* path) {
    HANDLE handle = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    CloseHandle(handle);
    return true;
}

int serve(HANDLE pipe, bool oneShot) {
    for (;;) {
        unsigned char type = 0;
        std::string payload;
        if (!readFrame(pipe, type, payload)) return 0;

        if (type == wbm::ipc::kFrameRequest) {
            const std::string id = extractString(payload, "id");
            const std::string method = extractString(payload, "method");
            std::string response = "{\"id\":\"" + id +
                                   "\",\"ok\":true,\"result\":{\"pong\":true,\"method\":\"" + method +
                                   "\",\"pid\":" + std::to_string(GetCurrentProcessId()) + "}}";
            if (!writeFrame(pipe, wbm::ipc::kFrameResponse, response)) return 0;
            if (oneShot) return 0;
        } else if (type == wbm::ipc::kFrameHeartbeat) {
            if (!writeFrame(pipe, wbm::ipc::kFrameHeartbeat, "{}")) return 0;
        } else if (type == wbm::ipc::kFrameShutdown) {
            return 0;  // 优雅停止：退出码 0，宿主编译为 Stopped 而非崩溃
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    std::string mode = "echo";
    std::string pipeName;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg.rfind("--mode=", 0) == 0) {
            mode = arg.substr(7);
        } else if (arg.rfind("--pipe=", 0) == 0) {
            pipeName = arg.substr(7);
        }
    }

    if (mode == "noconnect") {
        Sleep(20000);
        return 0;
    }
    if (mode == "sleep" || mode == "pipe=none") {
        Sleep(60000);
        return 0;
    }
    if (pipeName.empty()) {
        std::fprintf(stderr, "stub_module: 缺少 --pipe=<管道名>\n");
        return 2;
    }

    HANDLE pipe = INVALID_HANDLE_VALUE;
    if (!connectPipe(pipeName, pipe)) {
        std::fprintf(stderr, "stub_module: 连接管道失败\n");
        return 3;
    }

    if (mode == "crash") {
        ExitProcess(1);
    }
    if (mode == "crash-once") {
        // 首次运行（无标记文件）故意崩溃，由宿主自动重启；重启后正常服务
        const wchar_t* marker = L"stub_crash_once.marker";
        if (!fileExists(marker)) {
            HANDLE handle = CreateFileW(marker, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                        FILE_ATTRIBUTE_NORMAL, nullptr);
            if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
            ExitProcess(7);
        }
        return serve(pipe, false);
    }
    if (mode == "exit0") {
        ExitProcess(0);
    }
    if (mode == "seh") {
        RaiseException(0xC0000005u, 0, 0, nullptr);
        return 1;
    }
    if (mode == "hugeframe") {
        wbm::ipc::FrameHeader header{0xFFFFFFFFu, wbm::ipc::kFrameResponse};
        writeExact(pipe, &header, sizeof(header));
        Sleep(1000);
        ExitProcess(0);
    }
    if (mode == "hang") {
        for (;;) Sleep(1000);
    }
    if (mode == "grandchild") {
        const unsigned long child = spawnChild();
        const std::string event = "{\"event\":\"child\",\"data\":{\"pid\":" +
                                  std::to_string(child) + "}}";
        writeFrame(pipe, wbm::ipc::kFrameEvent, event);
    }

    const bool once = (mode == "once");
    return serve(pipe, once);
}
