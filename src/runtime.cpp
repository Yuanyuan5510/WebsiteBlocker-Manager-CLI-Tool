#include "runtime.h"

#include "ipc_protocol.h"
#include "job.h"
#include "minijson.h"
#include "pipe.h"
#include "util.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <deque>
#include <map>

namespace wbm {
namespace run {

namespace {

// ---------------------------------------------------------------------------
// 同步原语：本工程使用 MinGW win32 线程模型（无 std::thread / std::mutex）
// ---------------------------------------------------------------------------

class Mutex {
public:
    Mutex() { InitializeCriticalSection(&cs_); }
    ~Mutex() { DeleteCriticalSection(&cs_); }
    Mutex(const Mutex&) = delete;
    Mutex& operator=(const Mutex&) = delete;

    void lock() { EnterCriticalSection(&cs_); }
    void unlock() { LeaveCriticalSection(&cs_); }
    CRITICAL_SECTION* raw() { return &cs_; }

private:
    CRITICAL_SECTION cs_;
};

class LockGuard {
public:
    explicit LockGuard(Mutex& mutex) : mutex_(mutex) { mutex_.lock(); }
    ~LockGuard() { mutex_.unlock(); }
    LockGuard(const LockGuard&) = delete;
    LockGuard& operator=(const LockGuard&) = delete;

private:
    Mutex& mutex_;
};

class CondVar {
public:
    CondVar() { InitializeConditionVariable(&cv_); }
    CondVar(const CondVar&) = delete;
    CondVar& operator=(const CondVar&) = delete;

    void wait(Mutex& mutex) { SleepConditionVariableCS(&cv_, mutex.raw(), INFINITE); }
    // 返回 true 表示被唤醒，false 表示超时
    bool waitFor(Mutex& mutex, unsigned timeoutMs) {
        return SleepConditionVariableCS(&cv_, mutex.raw(), timeoutMs) != FALSE;
    }
    void notifyAll() { WakeAllConditionVariable(&cv_); }

private:
    CONDITION_VARIABLE cv_;
};

struct Thread {
    HANDLE handle = nullptr;
    std::function<void()>* body = nullptr;

    Thread() = default;
    Thread(const Thread&) = delete;
    Thread& operator=(const Thread&) = delete;
    ~Thread() { join(); }

    static DWORD WINAPI trampoline(LPVOID param) {
        auto* self = static_cast<Thread*>(param);
        self->body->operator()();
        delete self->body;
        self->body = nullptr;
        return 0;
    }

    // 注意：线程体在 join 前不可销毁 body，故 body 由线程自己释放
    bool start(std::function<void()> fn) {
        if (handle != nullptr) return false;
        body = new std::function<void()>(std::move(fn));
        handle = CreateThread(nullptr, 0, &Thread::trampoline, this, 0, nullptr);
        if (handle == nullptr) {
            delete body;
            body = nullptr;
            return false;
        }
        return true;
    }

    bool joinable() const { return handle != nullptr; }

    void join() {
        if (handle == nullptr) return;
        WaitForSingleObject(handle, INFINITE);
        CloseHandle(handle);
        handle = nullptr;
    }
};

long long nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::string errorText(int code, const std::string& message) {
    return "[" + std::to_string(code) + "] " + message;
}

std::wstring quoteArg(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos) return arg;
    std::wstring quoted;
    quoted.push_back(L'"');
    size_t backslashes = 0;
    for (wchar_t ch : arg) {
        if (ch == L'\\') {
            ++backslashes;
            continue;
        }
        if (ch == L'"') {
            quoted.append(backslashes * 2 + 1, L'\\');
            quoted.push_back(L'"');
            backslashes = 0;
            continue;
        }
        quoted.append(backslashes, L'\\');
        backslashes = 0;
        quoted.push_back(ch);
    }
    quoted.append(backslashes * 2, L'\\');
    quoted.push_back(L'"');
    return quoted;
}

// 管道名：\\.\pipe\WebsiteBlocker\<模块>\<进程id><计数><序号>（唯一，配合 FIRST_PIPE_INSTANCE 防冲突）
std::wstring makePipeName(const std::string& module) {
    static std::atomic<unsigned> counter{0};
    char buffer[160] = {0};
    std::snprintf(buffer, sizeof(buffer), "\\\\.\\pipe\\WebsiteBlocker\\%s\\%08x%08x%04x",
                  module.c_str(), static_cast<unsigned>(GetCurrentProcessId()),
                  static_cast<unsigned>(GetTickCount64() & 0xFFFFFFFFu),
                  static_cast<unsigned>(counter.fetch_add(1) & 0xFFFFu));
    return widen(std::string(buffer));
}

struct PendingRequest {
    Mutex mutex;
    CondVar cv;
    bool done = false;
    RequestResult result;
};

} // namespace

// 单模块运行时状态
struct ModuleRuntime {
    std::string name;
    std::wstring pipeName;
    HANDLE process = nullptr;
    HANDLE job = nullptr;
    unsigned long pid = 0;
    ipc::PipeServer pipe;

    Thread reader;
    Thread writer;
    Thread heartbeat;

    std::atomic<bool> stopping{false};      // 停止中：不再读写
    std::atomic<bool> expectedExit{false};  // 宿主主动停止，退出不记为崩溃
    std::atomic<bool> handshakeOk{false};
    std::atomic<bool> exited{false};
    std::atomic<bool> exitReported{false};
    std::atomic<bool> pipeFailed{false};
    std::atomic<bool> hangReported{false};

    Mutex stateMutex;
    CondVar stateCv;
    bool handshakeFinished = false;

    Mutex exitMutex;
    CondVar exitCv;
    DWORD exitCodeValue = 0;

    Mutex pendingMutex;
    std::map<std::string, std::shared_ptr<PendingRequest>> pending;

    Mutex queueMutex;
    CondVar queueCv;
    std::deque<std::pair<uint8_t, std::string>> queue;
    bool queueStop = false;

    std::atomic<long long> lastInboundMs{0};
    std::atomic<long long> lastHeartbeatMs{0};
    std::atomic<unsigned> requestSeq{0};

    ~ModuleRuntime() {
        if (process != nullptr) CloseHandle(process);
    }
};

struct RuntimeHost::Impl {
    // 一次托管会话：跨多次进程重启保持，直到正常退出 / 主动停止 / 崩溃超限
    struct Session {
        LaunchSpec spec;
        std::vector<long long> crashTimes;  // 滑动窗口内的崩溃时刻
        int restarts = 0;                   // 已自动重启次数
        bool finished = false;              // 会话结束，不再重启
        bool disabled = false;              // 崩溃超限被禁用
    };

    std::function<void(const ModuleEvent&)> callback;
    Mutex mutex;
    std::vector<std::shared_ptr<ModuleRuntime>> modules;
    // 已停止模块：进程句柄保留到宿主销毁，避免监控线程使用已关闭句柄
    std::vector<std::shared_ptr<ModuleRuntime>> retired;
    std::map<std::string, std::shared_ptr<Session>> sessions;
    CondVar sessionCv;  // 与 mutex 配合，通知会话结束

    // 自动重启调度：supervisor 线程按到期时间执行重启
    Mutex restartMutex;
    CondVar restartCv;
    std::vector<std::pair<std::string, long long>> restartQueue;
    bool restartStop = false;
    Thread supervisor;

    HANDLE stopEvent = nullptr;
    Thread monitor;

    explicit Impl(std::function<void(const ModuleEvent&)> fn) : callback(std::move(fn)) {}
    ~Impl() {
        // 先停自动重启调度，避免析构过程中再拉起新进程
        {
            LockGuard guard(restartMutex);
            restartStop = true;
        }
        restartCv.notifyAll();
        supervisor.join();

        if (stopEvent != nullptr) {
            SetEvent(stopEvent);
            monitor.join();
            CloseHandle(stopEvent);
            stopEvent = nullptr;
        }
    }

    void publish(const ModuleEvent& event) {
        if (callback) callback(event);
    }

    std::shared_ptr<ModuleRuntime> find(const std::string& name) {
        LockGuard guard(mutex);
        for (auto& module : modules) {
            if (module->name == name) return module;
        }
        return nullptr;
    }

    std::shared_ptr<ModuleRuntime> sharedInstance(ModuleRuntime* instance) {
        LockGuard guard(mutex);
        for (auto& module : modules) {
            if (module.get() == instance) return module;
        }
        return nullptr;
    }

    std::shared_ptr<Session> sessionFor(const std::string& name) {
        LockGuard guard(mutex);
        auto it = sessions.find(name);
        if (it == sessions.end()) return nullptr;
        return it->second;
    }

    bool sessionFinished(const std::string& name) {
        std::shared_ptr<Session> session = sessionFor(name);
        return session == nullptr || session->finished;
    }

    void finishSession(const std::string& name, bool disabled) {
        std::shared_ptr<Session> session = sessionFor(name);
        if (!session) return;
        session->finished = true;
        if (disabled) session->disabled = true;
        sessionCv.notifyAll();
    }

    // 回收实例资源：停读写/心跳线程、关管道与 Job
    void reapInstance(ModuleRuntime& module);
    // 从运行列表移到退役列表（进程句柄保留到宿主销毁）
    void retireInstance(const std::shared_ptr<ModuleRuntime>& module);
    void scheduleRestart(ModuleRuntime& module, Session& session);
    void restartInstance(const std::string& name);
    bool stopInstance(const std::string& name);

    static void monitorMain(Impl* self);
    static void supervisorMain(Impl* self);
    static void readerMain(Impl* self, ModuleRuntime* module);
    static void writerMain(Impl* self, ModuleRuntime* module);
    static void heartbeatMain(Impl* self, ModuleRuntime* module);

    void handleProcessExit(ModuleRuntime& module);
    bool startModule(const LaunchSpec& spec, std::string& error);
};

namespace {

bool enqueueFrame(ModuleRuntime& module, uint8_t type, std::string payload) {
    {
        LockGuard guard(module.queueMutex);
        if (module.queueStop) return false;
        module.queue.emplace_back(type, std::move(payload));
    }
    module.queueCv.notifyAll();
    return true;
}

void failPending(ModuleRuntime& module, const std::string& reason) {
    std::map<std::string, std::shared_ptr<PendingRequest>> pending;
    {
        LockGuard guard(module.pendingMutex);
        pending.swap(module.pending);
    }
    for (auto& kv : pending) {
        LockGuard guard(kv.second->mutex);
        if (kv.second->done) continue;
        kv.second->result.detail = reason;
        kv.second->done = true;
        kv.second->cv.notifyAll();
    }
}

// 响应帧：{"id":"...","ok":true,"result":{...}} / {"id":"...","ok":false,"error":{...}}
void handleResponseFrame(ModuleRuntime& module, const std::string& payload) {
    json::Value root;
    std::string jsonError;
    if (!json::parse(payload, root, jsonError) || !root.isObject()) return;

    const std::string id = root.stringOr("id", "");
    std::shared_ptr<PendingRequest> pending;
    {
        LockGuard guard(module.pendingMutex);
        auto it = module.pending.find(id);
        if (it == module.pending.end()) return;
        pending = it->second;
        module.pending.erase(it);
    }

    RequestResult result;
    result.transportOk = true;
    result.ok = root.boolOr("ok", false);
    if (const json::Value* value = root.find("result")) result.resultJson = json::dump(*value);
    if (const json::Value* error = root.find("error")) {
        if (error->isObject()) {
            result.errorCode = static_cast<int>(error->intOr("code", 0));
            result.errorMessage = error->stringOr("message", "");
        }
    }

    LockGuard guard(pending->mutex);
    pending->result = result;
    pending->done = true;
    pending->cv.notifyAll();
}

} // namespace

RuntimeHost::RuntimeHost(std::function<void(const ModuleEvent&)> callback)
    : impl_(new Impl(std::move(callback))) {
    impl_->stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (impl_->stopEvent != nullptr) {
        impl_->monitor.start([impl = impl_.get()] { Impl::monitorMain(impl); });
    }
    impl_->supervisor.start([impl = impl_.get()] { Impl::supervisorMain(impl); });
}

RuntimeHost::~RuntimeHost() {
    stopAll();  // Impl 析构会停止监控线程并释放残留句柄
}

void RuntimeHost::stopAll() {
    std::vector<std::string> names;
    {
        LockGuard guard(impl_->mutex);
        for (auto& module : impl_->modules) names.push_back(module->name);
        for (auto& kv : impl_->sessions) {
            if (!kv.second->finished) names.push_back(kv.first);
        }
    }
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    for (const std::string& name : names) stop(name);

    // 清掉尚未执行的重启任务
    {
        LockGuard guard(impl_->restartMutex);
        impl_->restartQueue.clear();
    }
}

bool RuntimeHost::start(const LaunchSpec& spec, std::string& error) {
    {
        LockGuard guard(impl_->mutex);
        auto it = impl_->sessions.find(spec.name);
        if (it != impl_->sessions.end() && !it->second->finished) {
            error = "模块已在运行：" + spec.name;
            return false;
        }
        // 先登记会话：进程可能在启动瞬间就崩溃，避免漏判重启
        auto session = std::make_shared<Impl::Session>();
        session->spec = spec;
        impl_->sessions[spec.name] = session;
    }
    if (!impl_->startModule(spec, error)) {
        LockGuard guard(impl_->mutex);
        impl_->sessions.erase(spec.name);
        return false;
    }
    return true;
}

bool RuntimeHost::Impl::startModule(const LaunchSpec& spec, std::string& error) {
    if (spec.name.empty() || spec.exePath.empty()) {
        error = errorText(ipc::kErrorLaunch, "启动参数不完整");
        return false;
    }
    {
        LockGuard guard(mutex);
        // 监控线程 WaitForMultipleObjects 上限 64（含全局停止事件）
        if (modules.size() + 1 >= 64) {
            error = errorText(ipc::kErrorIpc, "同时运行的模块数已达上限（63）");
            return false;
        }
    }
    if (find(spec.name) != nullptr) {
        error = errorText(ipc::kErrorLaunch, "模块已在运行：" + spec.name);
        return false;
    }

    auto module = std::make_shared<ModuleRuntime>();
    module->name = spec.name;
    module->pipeName = makePipeName(spec.name);

    module->job = createModuleJob();
    if (module->job == nullptr) {
        error = errorText(ipc::kErrorLaunch,
                          "创建 Job Object 失败：" + ipc::lastErrorText(GetLastError()));
        return false;
    }

    // 1) 先建管道 server：模块启动后 CreateFileW 必须能连上
    std::string pipeError;
    module->pipe = ipc::createPipeServer(module->pipeName, pipeError);
    if (!module->pipe.valid()) {
        CloseHandle(module->job);
        module->job = nullptr;
        error = errorText(ipc::kErrorLaunch, "创建命名管道失败：" + pipeError);
        return false;
    }

    // 2) 命令行：<exe> --pipe=<name> [透传参数...]
    std::wstring commandLine = quoteArg(spec.exePath) + L" --pipe=" + quoteArg(module->pipeName);
    for (const std::wstring& arg : spec.args) {
        commandLine += L" ";
        commandLine += quoteArg(arg);
    }
    std::vector<wchar_t> commandBuffer(commandLine.begin(), commandLine.end());
    commandBuffer.push_back(L'\0');

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};

    DWORD flags = CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT;
    if (!spec.console) flags |= CREATE_NO_WINDOW;

    const std::wstring workDir = spec.workDir;
    if (!CreateProcessW(spec.exePath.c_str(), commandBuffer.data(), nullptr, nullptr, FALSE, flags,
                        nullptr, workDir.empty() ? nullptr : workDir.c_str(), &startup, &info)) {
        const DWORD err = GetLastError();
        module->pipe.close();
        CloseHandle(module->job);
        module->job = nullptr;
        error = errorText(ipc::kErrorLaunch,
                          "启动模块进程失败（" + ipc::lastErrorText(err) + "）：" +
                              narrow(spec.exePath));
        return false;
    }

    // 3) 挂起状态下分配 Job：防止模块在 Assign 前派生逃逸的孙进程
    if (!AssignProcessToJobObject(module->job, info.hProcess)) {
        const DWORD err = GetLastError();
        TerminateProcess(info.hProcess, 1);
        CloseHandle(info.hThread);
        CloseHandle(info.hProcess);
        module->pipe.close();
        CloseHandle(module->job);
        module->job = nullptr;
        error = errorText(ipc::kErrorLaunch, "分配 Job Object 失败（" + ipc::lastErrorText(err) +
                                                "），已拒绝启动模块");
        return false;
    }

    module->process = info.hProcess;
    module->pid = info.dwProcessId;
    module->lastInboundMs = nowMs();
    module->lastHeartbeatMs = nowMs();

    {
        LockGuard guard(mutex);
        modules.push_back(module);
    }

    // 4) 线程先就绪（管道等待连接）再恢复执行
    module->reader.start([this, module] { Impl::readerMain(this, module.get()); });
    module->writer.start([this, module] { Impl::writerMain(this, module.get()); });
    module->heartbeat.start([this, module] { Impl::heartbeatMain(this, module.get()); });
    ResumeThread(info.hThread);
    CloseHandle(info.hThread);

    ModuleEvent event;
    event.kind = EventKind::Started;
    event.module = module->name;
    event.pid = module->pid;
    event.detail = narrow(module->pipeName);
    if (hostInJob()) event.detail += "（注意：宿主自身在 Job 中，依赖 Win8+ 嵌套 Job）";
    publish(event);
    return true;
}

void RuntimeHost::Impl::readerMain(Impl* self, ModuleRuntime* module) {
    // 1) 握手：等待模块连接管道（10 秒）
    bool accepted = false;
    const long long deadline = nowMs() + ipc::kHandshakeTimeoutMs;
    while (!module->stopping.load()) {
        const long long remain = deadline - nowMs();
        if (remain <= 0) break;
        const DWORD slice = static_cast<DWORD>(std::min<long long>(remain, 200));
        std::string acceptError;
        const ipc::AcceptResult result =
            ipc::acceptClient(module->pipe.handle, self->stopEvent, slice, acceptError);
        if (result == ipc::AcceptResult::Accepted) {
            accepted = true;
            break;
        }
        if (result == ipc::AcceptResult::Stopped) break;
    }

    {
        LockGuard guard(module->stateMutex);
        module->handshakeFinished = true;
    }
    module->stateCv.notifyAll();

    if (!accepted) {
        if (!module->stopping.load() && !module->expectedExit.load()) {
            ModuleEvent event;
            event.kind = EventKind::HandshakeFailed;
            event.module = module->name;
            event.pid = module->pid;
            event.errorCode = ipc::kErrorIpc;
            event.detail = "管道握手超时（" + std::to_string(ipc::kHandshakeTimeoutMs / 1000) +
                           " 秒），按启动失败处理";
            // 启动失败不算崩溃：标记预期退出后杀整个 Job
            module->expectedExit = true;
            self->publish(event);
            TerminateJobObject(module->job, 1);
        }
        return;
    }

    module->handshakeOk = true;
    module->lastInboundMs = nowMs();
    module->lastHeartbeatMs = nowMs();

    ModuleEvent ready;
    ready.kind = EventKind::Ready;
    ready.module = module->name;
    ready.pid = module->pid;
    ready.detail = narrow(module->pipeName);
    self->publish(ready);

    // 2) 读循环
    while (!module->stopping.load()) {
        uint8_t type = 0;
        std::string payload;
        std::string readError;
        if (!ipc::readFrame(module->pipe.handle, type, payload, readError)) {
            if (module->stopping.load()) break;
            // 进程已退出则交给监控线程判定正常退出 / 崩溃
            if (WaitForSingleObject(module->process, 500) == WAIT_OBJECT_0) break;
            module->pipeFailed = true;
            ModuleEvent event;
            event.kind = EventKind::PipeError;
            event.module = module->name;
            event.pid = module->pid;
            event.errorCode = ipc::kErrorIpc;
            event.detail = readError.empty() ? "管道连接异常断开" : readError;
            module->expectedExit = true;
            self->publish(event);
            TerminateJobObject(module->job, 1);
            break;
        }
        module->lastInboundMs = nowMs();

        if (type == ipc::kFrameResponse) {
            handleResponseFrame(*module, payload);
        } else if (type == ipc::kFrameEvent) {
            ModuleEvent event;
            event.kind = EventKind::ModuleEvent;
            event.module = module->name;
            event.pid = module->pid;
            event.payload = payload;
            self->publish(event);
        } else if (type == ipc::kFrameHeartbeat) {
            // 仅刷新存活时间
        } else if (type == ipc::kFrameShutdown) {
            ModuleEvent event;
            event.kind = EventKind::ModuleEvent;
            event.module = module->name;
            event.pid = module->pid;
            event.detail = "模块请求停止";
            event.payload = payload;
            module->expectedExit = true;
            self->publish(event);
        }
    }

    failPending(*module, "管道连接已断开");
}

void RuntimeHost::Impl::writerMain(Impl* self, ModuleRuntime* module) {
    (void)self;
    std::string writeError;
    for (;;) {
        std::pair<uint8_t, std::string> frame;
        {
            LockGuard guard(module->queueMutex);
            while (!module->queueStop && module->queue.empty()) {
                module->queueCv.wait(module->queueMutex);
            }
            if (module->queue.empty()) break;
            frame = std::move(module->queue.front());
            module->queue.pop_front();
        }
        if (!ipc::writeFrame(module->pipe.handle, frame.first, frame.second, writeError)) {
            if (!module->stopping.load()) module->pipeFailed = true;
            break;
        }
    }
}

void RuntimeHost::Impl::heartbeatMain(Impl* self, ModuleRuntime* module) {
    while (!module->stopping.load()) {
        {
            LockGuard guard(module->queueMutex);
            module->queueCv.waitFor(module->queueMutex, 200);
            if (module->queueStop) break;
        }
        if (!module->handshakeOk.load()) continue;

        const long long now = nowMs();
        if (now - module->lastHeartbeatMs.load() >=
            static_cast<long long>(ipc::kHeartbeatIntervalMs)) {
            module->lastHeartbeatMs = now;
            enqueueFrame(*module, ipc::kFrameHeartbeat, "{}");
        }
        if (!module->hangReported.load() &&
            now - module->lastInboundMs.load() >
                static_cast<long long>(ipc::kHeartbeatTimeoutMs)) {
            module->hangReported = true;
            ModuleEvent event;
            event.kind = EventKind::Hung;
            event.module = module->name;
            event.pid = module->pid;
            event.errorCode = ipc::kErrorIpc;
            event.detail = "模块 30 秒无心跳，疑似挂起";
            self->publish(event);
        }
    }
}

void RuntimeHost::Impl::handleProcessExit(ModuleRuntime& module) {
    // 监控线程与 stop() 可能同时到达，只上报一次
    bool expectedReport = false;
    if (!module.exitReported.compare_exchange_strong(expectedReport, true)) return;

    DWORD code = 0;
    if (!GetExitCodeProcess(module.process, &code)) code = static_cast<DWORD>(-1);

    ModuleEvent event;
    event.module = module.name;
    event.pid = module.pid;
    event.exitCode = code;
    if (module.expectedExit.load()) {
        event.kind = EventKind::Stopped;
    } else if (code == 0) {
        event.kind = EventKind::Exited;
    } else {
        event.kind = EventKind::Crashed;
        event.errorCode = ipc::kErrorCrash;
    }

    {
        LockGuard guard(module.exitMutex);
        module.exited = true;
        module.exitCodeValue = code;
    }
    module.exitCv.notifyAll();
    module.stateCv.notifyAll();

    failPending(module, "模块进程已退出");
    publish(event);

    // ---- 崩溃自动重启（M5）----
    std::shared_ptr<Session> session = sessionFor(module.name);
    if (!session || session->finished) return;

    if (event.kind != EventKind::Crashed) {
        // 正常退出 / 宿主停止：会话结束，不重启
        finishSession(module.name, false);
        return;
    }

    const RestartPolicy& policy = session->spec.restart;
    if (policy.maxRestarts <= 0) {
        finishSession(module.name, false);
        return;
    }

    // 滑动窗口统计：窗口外的旧崩溃不再计入
    const long long now = nowMs();
    std::vector<long long>& times = session->crashTimes;
    while (!times.empty() &&
           now - times.front() > static_cast<long long>(policy.windowMs)) {
        times.erase(times.begin());
    }

    if (static_cast<int>(times.size()) >= policy.maxRestarts) {
        finishSession(module.name, true);
        ModuleEvent disabled;
        disabled.kind = EventKind::RestartExhausted;
        disabled.module = module.name;
        disabled.pid = module.pid;
        disabled.exitCode = code;
        disabled.errorCode = ipc::kErrorCrash;
        disabled.detail = "崩溃超限：" + std::to_string(policy.windowMs / 1000) + " 秒内已崩溃 " +
                          std::to_string(static_cast<int>(times.size())) +
                          " 次，模块已禁用（不再自动重启）";
        publish(disabled);
        return;
    }

    times.push_back(now);
    session->restarts += 1;
    scheduleRestart(module, *session);
}

void RuntimeHost::Impl::reapInstance(ModuleRuntime& module) {
    module.stopping = true;
    {
        LockGuard guard(module.queueMutex);
        module.queueStop = true;
    }
    module.queueCv.notifyAll();
    if (module.pipe.valid()) CancelIoEx(module.pipe.handle, nullptr);
    module.reader.join();
    module.writer.join();
    module.heartbeat.join();
    module.pipe.close();
    if (module.job != nullptr) {
        CloseHandle(module.job);
        module.job = nullptr;
    }
}

void RuntimeHost::Impl::retireInstance(const std::shared_ptr<ModuleRuntime>& module) {
    LockGuard guard(mutex);
    modules.erase(std::remove(modules.begin(), modules.end(), module), modules.end());
    retired.push_back(module);
}

void RuntimeHost::Impl::scheduleRestart(ModuleRuntime& module, Session& session) {
    const RestartPolicy& policy = session.spec.restart;

    // 先回收旧实例，再用同名启动新实例
    std::shared_ptr<ModuleRuntime> instance = sharedInstance(&module);
    reapInstance(module);
    if (instance) retireInstance(instance);

    ModuleEvent restart;
    restart.kind = EventKind::Restarting;
    restart.module = module.name;
    restart.detail = "第 " + std::to_string(session.restarts) + "/" +
                     std::to_string(policy.maxRestarts) + " 次自动重启，间隔 " +
                     std::to_string(policy.delayMs) + " 毫秒";
    publish(restart);

    {
        LockGuard guard(restartMutex);
        restartQueue.emplace_back(module.name, nowMs() + static_cast<long long>(policy.delayMs));
    }
    restartCv.notifyAll();
}

void RuntimeHost::Impl::restartInstance(const std::string& name) {
    std::shared_ptr<Session> session = sessionFor(name);
    if (!session || session->finished) return;

    const LaunchSpec spec = session->spec;
    std::string error;
    if (!startModule(spec, error)) {
        ModuleEvent failed;
        failed.kind = EventKind::RestartFailed;
        failed.module = name;
        failed.errorCode = ipc::kErrorLaunch;
        failed.detail = "自动重启失败：" + error;
        publish(failed);
        finishSession(name, true);
        return;
    }
    // 启动期间可能已被停止 / 禁用
    if (sessionFinished(name)) stopInstance(name);
}

void RuntimeHost::Impl::supervisorMain(Impl* self) {
    for (;;) {
        std::string name;
        {
            LockGuard guard(self->restartMutex);
            for (;;) {
                if (self->restartStop) return;
                if (self->restartQueue.empty()) {
                    self->restartCv.wait(self->restartMutex);
                    continue;
                }
                const long long now = nowMs();
                size_t index = 0;
                long long earliest = self->restartQueue[0].second;
                for (size_t i = 1; i < self->restartQueue.size(); ++i) {
                    if (self->restartQueue[i].second < earliest) {
                        earliest = self->restartQueue[i].second;
                        index = i;
                    }
                }
                if (earliest > now) {
                    self->restartCv.waitFor(self->restartMutex,
                                            static_cast<unsigned>(earliest - now));
                    continue;
                }
                name = self->restartQueue[index].first;
                self->restartQueue.erase(self->restartQueue.begin() + index);
                break;
            }
        }
        self->restartInstance(name);
    }
}

void RuntimeHost::Impl::monitorMain(Impl* self) {
    for (;;) {
        std::vector<HANDLE> handles;
        std::vector<std::shared_ptr<ModuleRuntime>> snapshot;
        {
            LockGuard guard(self->mutex);
            handles.push_back(self->stopEvent);
            for (auto& module : self->modules) {
                if (module->exitReported.load()) continue;
                handles.push_back(module->process);
                snapshot.push_back(module);
            }
        }

        const DWORD wait =
            WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), FALSE, 200);
        if (wait == WAIT_OBJECT_0) return;  // 全局停止
        if (wait == WAIT_TIMEOUT) continue;
        if (wait == WAIT_FAILED) continue;  // 句柄可能被并发关闭，下一轮重建
        if (wait > WAIT_OBJECT_0 && wait < WAIT_OBJECT_0 + handles.size()) {
            const size_t index = static_cast<size_t>(wait - WAIT_OBJECT_0 - 1);
            if (index < snapshot.size()) self->handleProcessExit(*snapshot[index]);
        }
    }
}

bool RuntimeHost::waitForReady(const std::string& name, DWORD timeoutMs) {
    std::shared_ptr<ModuleRuntime> module = impl_->find(name);
    if (!module) return false;

    LockGuard guard(module->stateMutex);
    const long long deadline = nowMs() + timeoutMs;
    while (!module->handshakeFinished && !module->exited.load()) {
        const long long remain = deadline - nowMs();
        if (remain <= 0) return false;
        module->stateCv.waitFor(module->stateMutex, static_cast<unsigned>(remain));
    }
    return module->handshakeOk.load();
}

RequestResult RuntimeHost::request(const std::string& name, const std::string& method,
                                   const std::string& paramsJson, DWORD timeoutMs) {
    RequestResult result;
    std::shared_ptr<ModuleRuntime> module = impl_->find(name);
    if (!module) {
        result.detail = "模块未运行：" + name;
        return result;
    }
    if (!module->handshakeOk.load()) {
        result.detail = "模块尚未完成管道握手";
        return result;
    }

    const std::string id = std::to_string(++module->requestSeq) + "-" +
                           std::to_string(GetTickCount64());
    auto pending = std::make_shared<PendingRequest>();
    {
        LockGuard guard(module->pendingMutex);
        module->pending[id] = pending;
    }

    json::Value root = json::Value::makeObject();
    root.set("id", id);
    root.set("method", method);
    json::Value params;
    std::string parseError;
    if (!paramsJson.empty() && json::parse(paramsJson, params, parseError)) {
        root.set("params", params);
    } else {
        root.set("params", json::Value::makeObject());
    }

    if (!enqueueFrame(*module, ipc::kFrameRequest, json::dump(root))) {
        LockGuard guard(module->pendingMutex);
        module->pending.erase(id);
        result.detail = "管道已停止，请求未发送";
        return result;
    }

    bool finished = false;
    {
        LockGuard guard(pending->mutex);
        const long long deadline = nowMs() + timeoutMs;
        while (!pending->done) {
            const long long remain = deadline - nowMs();
            if (remain <= 0) break;
            pending->cv.waitFor(pending->mutex, static_cast<unsigned>(remain));
        }
        finished = pending->done;
        if (finished) result = pending->result;
    }
    if (!finished) {
        LockGuard guard(module->pendingMutex);
        module->pending.erase(id);
        result.timedOut = true;
        result.detail = "等待模块响应超时";
    }
    return result;
}

bool RuntimeHost::waitForExit(const std::string& name, DWORD timeoutMs) {
    std::shared_ptr<ModuleRuntime> module = impl_->find(name);
    if (!module) return true;

    LockGuard guard(module->exitMutex);
    if (timeoutMs == INFINITE) {
        while (!module->exited.load()) module->exitCv.wait(module->exitMutex);
        return true;
    }
    const long long deadline = nowMs() + timeoutMs;
    while (!module->exited.load()) {
        const long long remain = deadline - nowMs();
        if (remain <= 0) return false;
        module->exitCv.waitFor(module->exitMutex, static_cast<unsigned>(remain));
    }
    return true;
}

bool RuntimeHost::isRunning(const std::string& name) {
    std::shared_ptr<ModuleRuntime> module = impl_->find(name);
    if (!module) return false;
    return !module->exited.load();
}

unsigned long RuntimeHost::pid(const std::string& name) {
    std::shared_ptr<ModuleRuntime> module = impl_->find(name);
    return module ? module->pid : 0;
}

bool RuntimeHost::exitCodeOf(const std::string& name, DWORD& code) {
    std::shared_ptr<ModuleRuntime> module = impl_->find(name);
    if (!module) return false;
    LockGuard guard(module->exitMutex);
    if (!module->exited.load()) return false;
    code = module->exitCodeValue;
    return true;
}

bool RuntimeHost::stop(const std::string& name) {
    return impl_->stopInstance(name);
}

bool RuntimeHost::Impl::stopInstance(const std::string& name) {
    // 主动停止即结束会话：不再自动重启
    finishSession(name, false);

    std::shared_ptr<ModuleRuntime> module = find(name);
    if (!module) return false;

    // 已自行退出的模块保持原有判定（崩溃/正常退出），不要让宿主停止覆盖
    const bool alreadyExited = module->exited.load();
    if (!alreadyExited) module->expectedExit = true;
    // 1) 发 SHUTDOWN 帧，给模块优雅退出的机会
    enqueueFrame(*module, ipc::kFrameShutdown, "{\"timeoutMs\":5000}");

    // 2) 等 5 秒
    const DWORD wait = WaitForSingleObject(module->process, ipc::kShutdownGraceMs);

    // 3) 未退出 → 杀整个 Job（连带孙进程）
    if (wait != WAIT_OBJECT_0) {
        TerminateJobObject(module->job, 1);
        WaitForSingleObject(module->process, 2000);
    }

    // 4) 停线程：置标志 → 取消未完成管道 IO → join
    module->stopping = true;
    {
        LockGuard guard(module->queueMutex);
        module->queueStop = true;
    }
    module->queueCv.notifyAll();
    if (module->pipe.valid()) CancelIoEx(module->pipe.handle, nullptr);
    module->reader.join();
    module->writer.join();
    module->heartbeat.join();

    // 5) 关管道与 Job；KILL_ON_JOB_CLOSE 兜底
    module->pipe.close();
    if (module->job != nullptr) {
        CloseHandle(module->job);
        module->job = nullptr;
    }

    // 6) 监控线程可能还没轮询到退出状态：由停止路径补齐一次，保证事件不丢
    if (!module->exitReported.load()) handleProcessExit(*module);

    retireInstance(module);
    return true;
}

bool RuntimeHost::isSupervised(const std::string& name) {
    std::shared_ptr<Impl::Session> session = impl_->sessionFor(name);
    if (!session) return impl_->find(name) != nullptr;
    return !session->finished;
}

bool RuntimeHost::waitForFinished(const std::string& name, DWORD timeoutMs) {
    LockGuard guard(impl_->mutex);
    const long long deadline = (timeoutMs == INFINITE) ? -1 : nowMs() + timeoutMs;
    for (;;) {
        auto it = impl_->sessions.find(name);
        if (it == impl_->sessions.end() || it->second->finished) return true;
        if (deadline < 0) {
            impl_->sessionCv.wait(impl_->mutex);
            continue;
        }
        const long long remain = deadline - nowMs();
        if (remain <= 0) return false;
        impl_->sessionCv.waitFor(impl_->mutex, static_cast<unsigned>(remain));
    }
}

size_t RuntimeHost::size() {
    LockGuard guard(impl_->mutex);
    return impl_->modules.size();
}

} // namespace run
} // namespace wbm
