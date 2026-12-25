#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601  // CancelIoEx 需要 Vista+
#endif
#include <windows.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace wbm {
namespace ipc {

// 命名管道 server（单实例、字节模式、双向、重叠 IO）
struct PipeServer {
    HANDLE handle = INVALID_HANDLE_VALUE;

    PipeServer() = default;
    PipeServer(const PipeServer&) = delete;
    PipeServer& operator=(const PipeServer&) = delete;
    PipeServer(PipeServer&& other) noexcept : handle(other.handle) { other.handle = nullptr; }
    PipeServer& operator=(PipeServer&& other) noexcept {
        if (this != &other) {
            close();
            handle = other.handle;
            other.handle = nullptr;
        }
        return *this;
    }
    ~PipeServer() { close(); }

    bool valid() const { return handle != nullptr && handle != INVALID_HANDLE_VALUE; }
    void close();
};

enum class AcceptResult { Accepted, Timeout, Stopped, Failed };

// 格式化 Win32 错误码（UTF-8 中文/系统文本）
std::string lastErrorText(DWORD code);

// 创建管道实例（FILE_FLAG_FIRST_PIPE_INSTANCE 防重名）
PipeServer createPipeServer(const std::wstring& name, std::string& error);

// 等待模块连接：timeoutMs 为单次等待时长，超时返回 Timeout，stopEvent 触发返回 Stopped
AcceptResult acceptClient(HANDLE pipe, HANDLE stopEvent, DWORD timeoutMs, std::string& error);

// 部分读写循环
bool readExact(HANDLE pipe, void* buffer, size_t length, std::string& error);
bool writeExact(HANDLE pipe, const void* buffer, size_t length, std::string& error);

// 帧编解码：先校验长度再分配内存
bool readFrame(HANDLE pipe, uint8_t& type, std::string& payload, std::string& error);
bool writeFrame(HANDLE pipe, uint8_t type, std::string_view payload, std::string& error);

} // namespace ipc
} // namespace wbm
