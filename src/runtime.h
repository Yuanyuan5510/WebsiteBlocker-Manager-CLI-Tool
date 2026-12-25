#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601  // CancelIoEx / GetTickCount64 / 条件变量需要 Vista+
#endif
#include <windows.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace wbm {
namespace run {

// 模块生命周期事件
enum class EventKind {
    Started,          // 进程已创建
    Ready,            // 管道握手完成，可收发请求
    ModuleEvent,      // 模块主动上报 event 帧（payload 为原始 JSON）
    Exited,           // 正常退出（退出码 0）
    Crashed,          // 异常退出（退出码非 0），错误码 5003
    Stopped,          // 宿主主动停止（expected_exit），不算崩溃
    HandshakeFailed,  // 握手超时，错误码 5002
    Hung,             // 30 秒无心跳，错误码 5002
    PipeError,        // 管道异常断开，错误码 5002
    Restarting,       // 崩溃后已排入自动重启（detail 含次数与间隔）
    RestartExhausted, // 窗口内重启次数用尽，模块被禁用（5003）
    RestartFailed     // 自动重启时进程启动失败（5001）
};

struct ModuleEvent {
    EventKind kind = EventKind::Started;
    std::string module;
    unsigned long pid = 0;
    DWORD exitCode = 0;
    int errorCode = 0;
    std::string detail;
    std::string payload;
};

// 崩溃自动重启策略（§10：重启 N 次 / 窗口，超限禁用；不无限重启）
struct RestartPolicy {
    int maxRestarts = 3;       // 窗口内最多自动重启次数，0 = 关闭
    unsigned windowMs = 300000;  // 统计窗口（默认 5 分钟）
    unsigned delayMs = 1000;   // 每次重启前的等待时间
};

struct LaunchSpec {
    std::string name;                // 模块名（用于管道名与事件）
    std::wstring exePath;            // 入口 exe 绝对路径
    std::wstring workDir;            // 工作目录（active\）
    std::vector<std::wstring> args;  // 透传给模块的额外参数
    bool console = false;            // manifest 声明 console:true 时保留控制台
    RestartPolicy restart;           // 崩溃自动重启策略
};

struct RequestResult {
    bool transportOk = false;  // 成功收到响应帧
    bool timedOut = false;     // 等待响应超时
    bool ok = false;           // 响应中的 ok 字段
    std::string resultJson;    // result 的 JSON 文本
    int errorCode = 0;         // 响应 error.code
    std::string errorMessage;  // 响应 error.message
    std::string detail;        // 传输层错误描述
};

// 单进程内的模块运行时：每模块 reader/writer/心跳线程 + 宿主监控线程
class RuntimeHost {
public:
    explicit RuntimeHost(std::function<void(const ModuleEvent&)> callback);
    ~RuntimeHost();

    RuntimeHost(const RuntimeHost&) = delete;
    RuntimeHost& operator=(const RuntimeHost&) = delete;

    // 启动模块：建管道 → CREATE_SUSPENDED → Assign Job → Resume
    bool start(const LaunchSpec& spec, std::string& error);

    // 等待握手完成；超时返回 false
    bool waitForReady(const std::string& name, DWORD timeoutMs);

    // 发送请求并等待同 id 响应
    RequestResult request(const std::string& name, const std::string& method,
                          const std::string& paramsJson, DWORD timeoutMs);

    // 等待进程退出；返回 true 表示已退出
    bool waitForExit(const std::string& name, DWORD timeoutMs);

    bool isRunning(const std::string& name);
    unsigned long pid(const std::string& name);
    bool exitCodeOf(const std::string& name, DWORD& code);

    // 会话是否仍在托管（模块运行中，或崩溃后等待自动重启）
    bool isSupervised(const std::string& name);
    // 等待会话结束（进程退出且不再重启）；返回 true 表示已结束
    bool waitForFinished(const std::string& name, DWORD timeoutMs);

    // 优雅停止：SHUTDOWN → 等 5s → TerminateJobObject → 关 Job
    bool stop(const std::string& name);
    void stopAll();

    size_t size();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace run
} // namespace wbm
