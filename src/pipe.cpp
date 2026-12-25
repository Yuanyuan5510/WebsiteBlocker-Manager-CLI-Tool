#include "pipe.h"

#include "ipc_protocol.h"
#include "util.h"

#include <algorithm>

namespace wbm {
namespace ipc {

namespace {

// 单次重叠 IO 的等待上下文
struct IoContext {
    OVERLAPPED ov{};
    HANDLE event = nullptr;

    IoContext() {
        event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        ov.hEvent = event;
    }
    ~IoContext() {
        if (event != nullptr) CloseHandle(event);
    }
    bool valid() const { return event != nullptr; }
};

bool waitAndGet(HANDLE pipe, OVERLAPPED& ov, DWORD& transferred, std::string& error) {
    if (WaitForSingleObject(ov.hEvent, INFINITE) != WAIT_OBJECT_0) {
        error = "等待管道 IO 完成失败：" + lastErrorText(GetLastError());
        return false;
    }
    if (!GetOverlappedResult(pipe, &ov, &transferred, FALSE)) {
        error = lastErrorText(GetLastError());
        return false;
    }
    return true;
}

bool readSome(HANDLE pipe, void* buffer, DWORD length, DWORD& transferred, std::string& error) {
    IoContext ctx;
    if (!ctx.valid()) {
        error = "创建 IO 事件失败：" + lastErrorText(GetLastError());
        return false;
    }
    if (ReadFile(pipe, buffer, length, &transferred, &ctx.ov)) return true;
    const DWORD err = GetLastError();
    if (err != ERROR_IO_PENDING) {
        error = lastErrorText(err);
        return false;
    }
    return waitAndGet(pipe, ctx.ov, transferred, error);
}

bool writeSome(HANDLE pipe, const void* buffer, DWORD length, DWORD& transferred,
               std::string& error) {
    IoContext ctx;
    if (!ctx.valid()) {
        error = "创建 IO 事件失败：" + lastErrorText(GetLastError());
        return false;
    }
    if (WriteFile(pipe, buffer, length, &transferred, &ctx.ov)) return true;
    const DWORD err = GetLastError();
    if (err != ERROR_IO_PENDING) {
        error = lastErrorText(err);
        return false;
    }
    return waitAndGet(pipe, ctx.ov, transferred, error);
}

} // namespace

void PipeServer::close() {
    if (handle != nullptr && handle != INVALID_HANDLE_VALUE) {
        // 先断开客户端再关闭，避免残留连接
        DisconnectNamedPipe(handle);
        CloseHandle(handle);
    }
    handle = INVALID_HANDLE_VALUE;
}

std::string lastErrorText(DWORD code) {
    wchar_t* buffer = nullptr;
    const DWORD len = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, 0, reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
    std::string text;
    if (len > 0 && buffer != nullptr) {
        text = trim(narrow(std::wstring(buffer, len)));
        LocalFree(buffer);
    }
    if (text.empty()) text = "错误码 " + std::to_string(code);
    return text;
}

PipeServer createPipeServer(const std::wstring& name, std::string& error) {
    PipeServer server;
    server.handle = CreateNamedPipeW(
        name.c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
        1,          // 单实例足够（每模块一条）
        64 * 1024,  // 输出缓冲
        64 * 1024,  // 输入缓冲
        5000,       // 默认超时
        nullptr);
    if (server.handle == INVALID_HANDLE_VALUE) {
        error = lastErrorText(GetLastError());
        server.handle = INVALID_HANDLE_VALUE;
    }
    return server;
}

AcceptResult acceptClient(HANDLE pipe, HANDLE stopEvent, DWORD timeoutMs, std::string& error) {
    if (pipe == nullptr || pipe == INVALID_HANDLE_VALUE) {
        error = "管道句柄无效";
        return AcceptResult::Failed;
    }

    OVERLAPPED ov{};
    HANDLE ioEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (ioEvent == nullptr) {
        error = "创建连接事件失败：" + lastErrorText(GetLastError());
        return AcceptResult::Failed;
    }
    ov.hEvent = ioEvent;

    AcceptResult result = AcceptResult::Failed;
    if (ConnectNamedPipe(pipe, &ov)) {
        result = AcceptResult::Accepted;  // 同步完成（极少见）
    } else {
        const DWORD err = GetLastError();
        if (err == ERROR_PIPE_CONNECTED) {
            // 模块比 ConnectNamedPipe 更快地 CreateFileW，属于正常分支
            result = AcceptResult::Accepted;
        } else if (err != ERROR_IO_PENDING) {
            error = lastErrorText(err);
            result = AcceptResult::Failed;
        } else {
            HANDLE waits[2] = {ioEvent, stopEvent};
            const DWORD count = (stopEvent != nullptr) ? 2 : 1;
            const DWORD wait = WaitForMultipleObjects(count, waits, FALSE, timeoutMs);
            if (stopEvent != nullptr && wait == WAIT_OBJECT_0 + 1) {
                CancelIoEx(pipe, &ov);
                result = AcceptResult::Stopped;
            } else if (wait == WAIT_OBJECT_0) {
                DWORD transferred = 0;
                if (GetOverlappedResult(pipe, &ov, &transferred, FALSE)) {
                    result = AcceptResult::Accepted;
                } else {
                    error = lastErrorText(GetLastError());
                    result = AcceptResult::Failed;
                }
            } else if (wait == WAIT_TIMEOUT) {
                CancelIoEx(pipe, &ov);
                result = AcceptResult::Timeout;
            } else {
                error = "等待模块连接失败：" + lastErrorText(GetLastError());
                result = AcceptResult::Failed;
            }
        }
    }

    CloseHandle(ioEvent);
    return result;
}

bool readExact(HANDLE pipe, void* buffer, size_t length, std::string& error) {
    auto* cursor = static_cast<uint8_t*>(buffer);
    while (length > 0) {
        DWORD got = 0;
        if (!readSome(pipe, cursor, static_cast<DWORD>(length), got, error)) return false;
        if (got == 0) {
            error = "管道已断开（读取到 0 字节）";
            return false;
        }
        cursor += got;
        length -= got;
    }
    return true;
}

bool writeExact(HANDLE pipe, const void* buffer, size_t length, std::string& error) {
    auto* cursor = static_cast<const uint8_t*>(buffer);
    while (length > 0) {
        DWORD put = 0;
        if (!writeSome(pipe, cursor, static_cast<DWORD>(length), put, error)) return false;
        cursor += put;
        length -= put;
    }
    return true;
}

bool readFrame(HANDLE pipe, uint8_t& type, std::string& payload, std::string& error) {
    FrameHeader header{};
    if (!readExact(pipe, &header, sizeof(header), error)) return false;
    if (header.length > kMaxFrameLength) {
        // 恶意/损坏帧：不分配内存，直接断开
        error = "帧长度超限（" + std::to_string(header.length) + " 字节，上限 " +
                std::to_string(kMaxFrameLength) + "）";
        return false;
    }
    payload.resize(header.length);
    if (header.length != 0 && !readExact(pipe, &payload[0], header.length, error)) return false;
    type = header.type;
    return true;
}

bool writeFrame(HANDLE pipe, uint8_t type, std::string_view payload, std::string& error) {
    if (payload.size() > kMaxFrameLength) {
        error = "待发送帧长度超限：" + std::to_string(payload.size());
        return false;
    }
    FrameHeader header{static_cast<uint32_t>(payload.size()), type};
    if (!writeExact(pipe, &header, sizeof(header), error)) return false;
    if (!payload.empty() && !writeExact(pipe, payload.data(), payload.size(), error)) return false;
    return true;
}

} // namespace ipc
} // namespace wbm
