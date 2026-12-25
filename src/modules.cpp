#include "modules.h"

#include "http.h"
#include "ipc_protocol.h"
#include "minijson.h"
#include "runtime.h"
#include "semver.h"
#include "sha256.h"
#include "util.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace wbm {
namespace mods {

namespace {

const int kHostAbiVersion = 1;          // 宿主 ABI 版本（manifest.abiVersion 需一致）
const char* kToolVersion = "0.0.1";
const unsigned long long kReleaseCacheTtlSeconds = 6ULL * 60 * 60;
const unsigned long long kMaxExtractBytes = 2ULL * 1024 * 1024 * 1024;

// ---------------------------------------------------------------------------
// 基础字符串 / 路径工具
// ---------------------------------------------------------------------------

std::string toLower(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

bool endsWithNoCase(const std::string& text, const std::string& suffix) {
    if (text.size() < suffix.size()) return false;
    return toLower(text.substr(text.size() - suffix.size())) == toLower(suffix);
}

bool startsWith(const std::string& text, const std::string& prefix) {
    return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
}

bool isModuleNameValid(const std::string& name) {
    if (name.empty()) return false;
    const char first = name[0];
    if (!((first >= 'a' && first <= 'z') || (first >= '0' && first <= '9'))) return false;
    for (char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok) return false;
    }
    return true;
}

bool isRepoValid(const std::string& repo) {
    const size_t slash = repo.find('/');
    if (slash == std::string::npos || slash == 0 || slash + 1 >= repo.size()) return false;
    if (repo.find('/', slash + 1) != std::string::npos) return false;
    for (char c : repo) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '/';
        if (!ok) return false;
    }
    return true;
}

bool isHexString(const std::string& text, size_t expectedLength) {
    if (text.size() != expectedLength) return false;
    for (char c : text) {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!ok) return false;
    }
    return true;
}

std::wstring localAppDataDir() {
    wchar_t buf[MAX_PATH] = {0};
    const DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    if (len > 0 && len < MAX_PATH) return std::wstring(buf, len);
    return getAppDataDir();
}

std::wstring dataRoot() {
    return joinPath(joinPath(localAppDataDir(), L"WebsiteBlocker"), L"manager");
}
std::wstring modulesDir() { return joinPath(dataRoot(), L"modules"); }
std::wstring modulesStatePath() { return joinPath(modulesDir(), L".state.json"); }
std::wstring modulesLockPath() { return joinPath(modulesDir(), L".state.lock"); }
std::wstring releasesCacheDir() { return joinPath(joinPath(modulesDir(), L"cache"), L"releases"); }
std::wstring assetsCacheDir() { return joinPath(joinPath(modulesDir(), L"cache"), L"assets"); }
std::wstring logFilePath() { return joinPath(joinPath(modulesDir(), L"logs"), L"manager.log"); }

std::wstring tempDir() {
    wchar_t buf[MAX_PATH] = {0};
    const DWORD len = GetTempPathW(MAX_PATH, buf);
    if (len > 0 && len < MAX_PATH) return std::wstring(buf, len);
    return L".";
}

std::wstring moduleDir(const std::string& name) { return joinPath(modulesDir(), widen(name)); }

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

std::string nowUtcString() {
    SYSTEMTIME st;
    GetSystemTime(&st);
    char buf[32] = {0};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ", st.wYear, st.wMonth,
                  st.wDay, st.wHour, st.wMinute, st.wSecond);
    return std::string(buf);
}

unsigned long long nowUnixSeconds() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER value;
    value.LowPart = ft.dwLowDateTime;
    value.HighPart = ft.dwHighDateTime;
    return (value.QuadPart - 116444736000000000ULL) / 10000000ULL;
}

// 终端显示宽度（UTF-8，CJK 记 2 列），用于表格对齐
size_t displayWidth(const std::string& text) {
    size_t width = 0;
    size_t i = 0;
    while (i < text.size()) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c < 0x80) {
            ++width;
            ++i;
        } else if ((c >> 5) == 0x06) {
            width += 1;
            i += 2;
        } else if ((c >> 4) == 0x0E) {
            width += 2;
            i += 3;
        } else {
            width += 2;
            i += 4;
        }
    }
    return width;
}

std::string padRight(const std::string& text, size_t width) {
    const size_t current = displayWidth(text);
    if (current >= width) return text;
    return text + std::string(width - current, ' ');
}

// ---------------------------------------------------------------------------
// 日志与错误输出
// ---------------------------------------------------------------------------

void logLine(const std::string& text) {
    const std::wstring path = logFilePath();
    ensureDirectory(dirName(path));
    HANDLE handle = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                               OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return;
    const std::string line = "[" + nowLocalString() + "] " + text + "\r\n";
    DWORD written = 0;
    WriteFile(handle, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
    CloseHandle(handle);
}

std::string stripCodePrefix(const std::string& text) {
    if (!text.empty() && text[0] == '[') {
        const size_t close = text.find(']');
        if (close != std::string::npos) return trim(text.substr(close + 1));
    }
    return text;
}

int fail(int code, const std::string& rawMessage) {
    // 允许传入带内部错误码的文本，避免双重前缀
    const std::string message = stripCodePrefix(rawMessage);
    std::cout << "[错误 " << code << "] " << message << "\n";
    logLine("ERROR " + std::to_string(code) + " " + message);
    return 1;
}

std::string errorText(int code, const std::string& message) {
    return "[" + std::to_string(code) + "] " + message;
}

// ---------------------------------------------------------------------------
// 文件系统操作
// ---------------------------------------------------------------------------

std::vector<std::wstring> listSubdirectories(const std::wstring& dir) {
    std::vector<std::wstring> out;
    WIN32_FIND_DATAW data;
    HANDLE handle = FindFirstFileW(joinPath(dir, L"*").c_str(), &data);
    if (handle == INVALID_HANDLE_VALUE) return out;
    do {
        const std::wstring name = data.cFileName;
        if (name == L"." || name == L"..") continue;
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            out.push_back(name);
        }
    } while (FindNextFileW(handle, &data));
    FindClose(handle);
    return out;
}

std::vector<std::wstring> listEntries(const std::wstring& dir) {
    std::vector<std::wstring> out;
    WIN32_FIND_DATAW data;
    HANDLE handle = FindFirstFileW(joinPath(dir, L"*").c_str(), &data);
    if (handle == INVALID_HANDLE_VALUE) return out;
    do {
        const std::wstring name = data.cFileName;
        if (name == L"." || name == L"..") continue;
        out.push_back(name);
    } while (FindNextFileW(handle, &data));
    FindClose(handle);
    return out;
}

bool removeDirectoryRecursive(const std::wstring& path) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) return true;
    if ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        return DeleteFileW(path.c_str()) != 0;
    }

    bool ok = true;
    for (const std::wstring& name : listEntries(path)) {
        const std::wstring child = joinPath(path, name);
        const DWORD childAttr = GetFileAttributesW(child.c_str());
        if (childAttr != INVALID_FILE_ATTRIBUTES && (childAttr & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
            (childAttr & FILE_ATTRIBUTE_REPARSE_POINT) == 0) {
            if (!removeDirectoryRecursive(child)) ok = false;
        } else {
            SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
            if (!DeleteFileW(child.c_str())) ok = false;
        }
    }
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    if (!RemoveDirectoryW(path.c_str())) ok = false;
    return ok;
}

// 扫描目录：检测符号链接/硬链接逃逸，并统计解压后体积
bool inspectTree(const std::wstring& dir, unsigned long long& totalBytes,
                 std::wstring& badPath, size_t& entryCount) {
    WIN32_FIND_DATAW data;
    HANDLE handle = FindFirstFileW(joinPath(dir, L"*").c_str(), &data);
    if (handle == INVALID_HANDLE_VALUE) return true;
    do {
        const std::wstring name = data.cFileName;
        if (name == L"." || name == L"..") continue;
        const std::wstring full = joinPath(dir, name);
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            badPath = full;
            FindClose(handle);
            return false;
        }
        ++entryCount;
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            if (!inspectTree(full, totalBytes, badPath, entryCount)) {
                FindClose(handle);
                return false;
            }
        } else {
            totalBytes += (static_cast<unsigned long long>(data.nFileSizeHigh) << 32) |
                          data.nFileSizeLow;
        }
    } while (FindNextFileW(handle, &data));
    FindClose(handle);
    return true;
}

bool runProcess(const std::wstring& commandLine, const std::wstring& workDir,
                const std::wstring& stdoutPath, DWORD& exitCode, std::string& error) {
    SECURITY_ATTRIBUTES sa;
    ZeroMemory(&sa, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE out = INVALID_HANDLE_VALUE;
    if (!stdoutPath.empty()) {
        out = CreateFileW(stdoutPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa,
                          CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (out == INVALID_HANDLE_VALUE) {
            error = "无法创建命令输出文件，错误码 " + std::to_string(GetLastError());
            return false;
        }
    }

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = (out != INVALID_HANDLE_VALUE) ? out : GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = si.hStdOutput;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));

    std::vector<wchar_t> buffer(commandLine.begin(), commandLine.end());
    buffer.push_back(L'\0');

    const BOOL created = CreateProcessW(
        nullptr, buffer.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
        workDir.empty() ? nullptr : workDir.c_str(), &si, &pi);
    if (out != INVALID_HANDLE_VALUE) CloseHandle(out);

    if (!created) {
        error = "启动子进程失败，错误码 " + std::to_string(GetLastError());
        return false;
    }

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    exitCode = code;
    return true;
}

std::wstring systemTarPath() {
    wchar_t dir[MAX_PATH] = {0};
    const UINT len = GetSystemDirectoryW(dir, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return std::wstring();
    return joinPath(std::wstring(dir, len), L"tar.exe");
}

// ---------------------------------------------------------------------------
// manifest.json（§5.1）
// ---------------------------------------------------------------------------

struct Manifest {
    int schemaVersion = 0;
    std::string name;
    std::string versionText;
    Version version;
    int abiVersion = 0;
    std::string entry;
    std::string checksum;
    bool console = false;  // true 时模块保留控制台窗口（默认 CREATE_NO_WINDOW）
    std::map<std::string, std::string> dependencies;
};

bool isSafeRelativeEntry(const std::string& entry) {
    if (entry.empty()) return false;
    if (entry[0] == '/' || entry[0] == '\\') return false;
    if (entry.size() >= 2 && entry[1] == ':') return false;
    std::string normalized = entry;
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    size_t start = 0;
    while (start <= normalized.size()) {
        const size_t slash = normalized.find('/', start);
        const std::string part =
            normalized.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (part == "..") return false;
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return true;
}

bool parseManifest(const std::string& text, Manifest& out, std::string& error) {
    json::Value root;
    std::string jsonError;
    if (!json::parse(text, root, jsonError)) {
        error = errorText(1002, "manifest.json 不是合法 JSON：" + jsonError);
        return false;
    }
    if (!root.isObject()) {
        error = errorText(1002, "manifest.json 顶层必须是对象");
        return false;
    }

    Manifest manifest;
    manifest.schemaVersion = static_cast<int>(root.intOr("schemaVersion", 0));
    if (manifest.schemaVersion != 1) {
        error = errorText(1002, "不支持的 schemaVersion: " + std::to_string(manifest.schemaVersion));
        return false;
    }

    manifest.name = root.stringOr("name", "");
    if (!isModuleNameValid(manifest.name)) {
        error = errorText(1002, "manifest.name 非法（需匹配 [a-z0-9][a-z0-9-_]*）：" + manifest.name);
        return false;
    }

    manifest.versionText = root.stringOr("version", "");
    if (!parseVersion(manifest.versionText, manifest.version)) {
        error = errorText(1002, "manifest.version 不是合法 semver：" + manifest.versionText);
        return false;
    }

    const json::Value* abi = root.find("abiVersion");
    if (abi == nullptr || !abi->isNumber()) {
        error = errorText(1002, "manifest.abiVersion 缺失或不是数字");
        return false;
    }
    manifest.abiVersion = static_cast<int>(abi->number);

    manifest.entry = root.stringOr("entry", "");
    if (!isSafeRelativeEntry(manifest.entry)) {
        error = errorText(1002, "manifest.entry 必须是 active\\ 内的相对路径：" + manifest.entry);
        return false;
    }
    if (!endsWithNoCase(manifest.entry, ".exe")) {
        error = errorText(1002, "manifest.entry 必须指向 .exe：" + manifest.entry);
        return false;
    }

    manifest.console = root.boolOr("console", false);
    manifest.checksum = root.stringOr("checksum", "");
    if (!manifest.checksum.empty()) {
        std::string hex = manifest.checksum;
        if (startsWith(toLower(hex), "sha256:")) hex = hex.substr(7);
        if (!isHexString(hex, 64)) {
            error = errorText(1002, "manifest.checksum 格式非法（应为 sha256:<64 位十六进制>）");
            return false;
        }
    }

    const json::Value* deps = root.find("dependencies");
    if (deps != nullptr && !deps->isNull()) {
        if (!deps->isObject()) {
            error = errorText(1002, "manifest.dependencies 必须是对象");
            return false;
        }
        for (const auto& kv : deps->obj) {
            if (!kv.second.isString() || !validConstraint(kv.second.str)) {
                error = errorText(1002, "依赖约束非法：" + kv.first + " = " + kv.second.str);
                return false;
            }
            manifest.dependencies[kv.first] = kv.second.str;
        }
    }

    out = manifest;
    return true;
}

bool loadManifestFile(const std::wstring& path, Manifest& out, std::string& error) {
    if (!fileExists(path)) {
        error = errorText(1001, "缺少 manifest.json：" + narrow(path));
        return false;
    }
    std::string text;
    if (!readFileUtf8(path, text)) {
        error = errorText(1001, "无法读取 manifest.json：" + narrow(path));
        return false;
    }
    return parseManifest(text, out, error);
}

// ---------------------------------------------------------------------------
// state.json（§5.2）
// ---------------------------------------------------------------------------

struct ModuleRecord {
    std::string version;
    std::string scope = "user";
    std::string managed = "false";  // "true" | "false" | "pinned"
    std::string source;             // github | manual
    std::string repo;
    std::string commit;
    std::string assetSha256;
    std::string contentSha256;
    std::string tag;
    std::string installedAt;
    bool enabled = true;

    bool isManaged() const { return managed == "true" || managed == "pinned"; }
    bool isPinned() const { return managed == "pinned"; }
};

struct StateDoc {
    int schemaVersion = 1;
    std::map<std::string, ModuleRecord> modules;
};

bool loadState(StateDoc& state, std::string& error) {
    state = StateDoc();
    const std::wstring path = modulesStatePath();
    if (!fileExists(path)) return true;

    std::string text;
    if (!readFileUtf8(path, text)) {
        error = errorText(6002, "无法读取 " + narrow(path));
        return false;
    }
    json::Value root;
    std::string jsonError;
    if (!json::parse(text, root, jsonError)) {
        error = errorText(6002, "state.json 损坏：" + jsonError);
        return false;
    }
    if (!root.isObject()) {
        error = errorText(6002, "state.json 顶层必须是对象");
        return false;
    }

    state.schemaVersion = static_cast<int>(root.intOr("schemaVersion", 1));
    const json::Value* modules = root.find("modules");
    if (modules == nullptr || !modules->isObject()) return true;

    for (const auto& kv : modules->obj) {
        if (!kv.second.isObject()) continue;
        const json::Value& item = kv.second;
        ModuleRecord record;
        record.version = item.stringOr("version", "");
        record.scope = item.stringOr("scope", "user");
        record.source = item.stringOr("source", "");
        record.installedAt = item.stringOr("installedAt", "");
        record.enabled = item.boolOr("enabled", true);

        const json::Value* managed = item.find("managed");
        if (managed != nullptr && managed->isString()) {
            record.managed = managed->str;
        } else if (managed != nullptr && managed->isBool()) {
            record.managed = managed->boolean ? "true" : "false";
        } else {
            record.managed = "false";
        }

        const json::Value* provenance = item.find("provenance");
        if (provenance != nullptr && provenance->isObject()) {
            record.repo = provenance->stringOr("repo", "");
            record.commit = provenance->stringOr("commit", "");
            record.assetSha256 = provenance->stringOr("assetSha256", "");
            record.contentSha256 = provenance->stringOr("contentSha256", "");
            record.tag = provenance->stringOr("tag", "");
        }
        state.modules[kv.first] = record;
    }
    return true;
}

bool saveState(const StateDoc& state, std::string& error) {
    if (!ensureDirectory(modulesDir())) {
        error = errorText(6002, "无法创建模块目录：" + narrow(modulesDir()));
        return false;
    }

    json::Value modules = json::Value::makeObject();
    for (const auto& kv : state.modules) {
        const ModuleRecord& record = kv.second;
        json::Value item = json::Value::makeObject();
        item.set("version", record.version);
        item.set("scope", record.scope);
        item.set("managed", record.managed);
        item.set("source", record.source);

        json::Value provenance = json::Value::makeObject();
        if (!record.repo.empty()) provenance.set("repo", record.repo);
        if (!record.commit.empty()) provenance.set("commit", record.commit);
        if (!record.assetSha256.empty()) provenance.set("assetSha256", record.assetSha256);
        if (!record.contentSha256.empty()) provenance.set("contentSha256", record.contentSha256);
        if (!record.tag.empty()) provenance.set("tag", record.tag);
        item.set("provenance", provenance);

        item.set("installedAt", record.installedAt);
        item.set("enabled", record.enabled);
        modules.set(kv.first, item);
    }

    json::Value root = json::Value::makeObject();
    root.set("schemaVersion", static_cast<long long>(state.schemaVersion));
    root.set("modules", modules);

    const std::string text = json::dump(root, 2) + "\n";
    const std::wstring path = modulesStatePath();
    const std::wstring temp = path + L".tmp";

    // 原子写：先写 .tmp 再替换
    if (!writeFileUtf8(temp, text)) {
        error = errorText(6002, "无法写入临时状态文件：" + narrow(temp));
        return false;
    }
    if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(temp.c_str());
        error = errorText(6002, "无法替换 state.json，错误码 " + std::to_string(GetLastError()));
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// 全局事务锁（§9）
// ---------------------------------------------------------------------------

class StateLock {
public:
    ~StateLock() { release(); }

    bool acquire(int timeoutMs, std::string& error) {
        if (!ensureDirectory(modulesDir())) {
            error = errorText(6001, "无法创建模块目录：" + narrow(modulesDir()));
            return false;
        }
        handle_ = CreateFileW(modulesLockPath().c_str(), GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle_ == INVALID_HANDLE_VALUE) {
            error = errorText(6001, "无法打开事务锁，错误码 " + std::to_string(GetLastError()));
            return false;
        }
        const DWORD start = GetTickCount();
        while (true) {
            OVERLAPPED overlapped;
            ZeroMemory(&overlapped, sizeof(overlapped));
            if (LockFileEx(handle_, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0,
                           &overlapped)) {
                return true;
            }
            if (GetTickCount() - start > static_cast<DWORD>(timeoutMs)) {
                error = errorText(6001, "等待事务锁超时（其他实例正在安装/更新）");
                CloseHandle(handle_);
                handle_ = INVALID_HANDLE_VALUE;
                return false;
            }
            Sleep(100);
        }
    }

private:
    void release() {
        if (handle_ == INVALID_HANDLE_VALUE) return;
        OVERLAPPED overlapped;
        ZeroMemory(&overlapped, sizeof(overlapped));
        UnlockFileEx(handle_, 0, 1, 0, &overlapped);
        CloseHandle(handle_);
        handle_ = INVALID_HANDLE_VALUE;
    }

    HANDLE handle_ = INVALID_HANDLE_VALUE;
};

// ---------------------------------------------------------------------------
// 发现（§6）
// ---------------------------------------------------------------------------

struct DiscoveredModule {
    std::string name;
    std::wstring dir;
    bool recognized = false;
    std::string reason;
    Manifest manifest;
    bool abiCompatible = true;
};

void scanModules(std::vector<DiscoveredModule>& out) {
    out.clear();
    if (!ensureDirectory(modulesDir())) return;

    for (const std::wstring& nameW : listSubdirectories(modulesDir())) {
        const std::string name = narrow(nameW);
        if (name.empty() || name[0] == '.') continue;
        if (name == "cache" || name == "logs") continue;

        DiscoveredModule module;
        module.name = name;
        module.dir = joinPath(modulesDir(), nameW);

        const std::wstring activeDir = joinPath(module.dir, L"active");
        std::string error;
        if (!loadManifestFile(joinPath(activeDir, L"manifest.json"), module.manifest, error)) {
            module.reason = error;
        } else if (module.manifest.name != name) {
            module.reason = errorText(1002, "manifest.name（" + module.manifest.name +
                                                "）与目录名（" + name + "）不一致");
        } else if (!fileExists(joinPath(activeDir, widen(module.manifest.entry)))) {
            module.reason = errorText(1001, "入口文件不存在：" + module.manifest.entry);
        } else {
            module.recognized = true;
            module.abiCompatible = (module.manifest.abiVersion == kHostAbiVersion);
        }
        out.push_back(module);
    }

    std::sort(out.begin(), out.end(),
              [](const DiscoveredModule& a, const DiscoveredModule& b) { return a.name < b.name; });
}

// 内容哈希：manifest 与入口文件长度前缀拼接后取 SHA-256（§6 基线）
bool computeContentHash(const std::wstring& rootDir, const Manifest& manifest,
                        std::string& hexLower, std::string& error) {
    std::string manifestBytes;
    if (!readFileUtf8(joinPath(rootDir, L"manifest.json"), manifestBytes)) {
        error = errorText(1001, "无法读取 manifest.json 用于计算哈希");
        return false;
    }
    std::string entryBytes;
    if (!readFileUtf8(joinPath(rootDir, widen(manifest.entry)), entryBytes)) {
        error = errorText(1001, "无法读取入口文件用于计算哈希：" + manifest.entry);
        return false;
    }

    auto appendLength = [](std::string& buffer, size_t length) {
        for (int i = 0; i < 8; ++i) {
            buffer.push_back(static_cast<char>((length >> (8 * i)) & 0xFF));
        }
    };

    std::string buffer;
    appendLength(buffer, manifestBytes.size());
    buffer += manifestBytes;
    appendLength(buffer, entryBytes.size());
    buffer += entryBytes;
    return sha256Buffer(buffer, hexLower);
}

struct DiscoveredView {
    std::vector<DiscoveredModule> modules;
    StateDoc state;
};

// 发现即纳入（§11）：合法的手动模块写入 state（managed=false）
bool refreshDiscovery(DiscoveredView& view, bool& changed, std::string& error) {
    changed = false;
    if (!loadState(view.state, error)) return false;
    scanModules(view.modules);

    for (const DiscoveredModule& module : view.modules) {
        if (!module.recognized) continue;
        if (view.state.modules.find(module.name) != view.state.modules.end()) continue;

        ModuleRecord record;
        record.version = module.manifest.versionText;
        record.scope = "user";
        record.managed = "false";
        record.source = "manual";
        record.installedAt = nowUtcString();
        record.enabled = true;

        std::string hashError;
        std::string hex;
        if (computeContentHash(joinPath(module.dir, L"active"), module.manifest, hex, hashError)) {
            record.contentSha256 = hex;
        } else {
            logLine("WARN 基线哈希失败 " + module.name + "：" + hashError);
        }
        view.state.modules[module.name] = record;
        changed = true;
    }

    if (changed && !saveState(view.state, error)) return false;
    return true;
}

enum class Health { Ok, Dirty, Missing, Invalid };

Health checkHealth(const DiscoveredModule& module, const ModuleRecord* record,
                   std::string& detail) {
    if (!module.recognized) {
        detail = module.reason;
        return Health::Invalid;
    }
    if (record == nullptr || record->contentSha256.empty()) return Health::Ok;

    std::string error;
    std::string hex;
    if (!computeContentHash(joinPath(module.dir, L"active"), module.manifest, hex, error)) {
        detail = error;
        return Health::Missing;
    }
    if (hex != toLower(record->contentSha256)) {
        detail = record->isManaged() ? "托管模块拒绝加载" : "需用户确认";
        return Health::Dirty;
    }
    return Health::Ok;
}

// ---------------------------------------------------------------------------
// modules.json 内置映射（§5.3）
// ---------------------------------------------------------------------------

struct ModuleMapping {
    std::string repo;
    std::string assetPattern;
};

bool loadModuleMapping(const std::string& name, ModuleMapping& out) {
    const std::wstring candidates[] = {
        joinPath(getExeDir(), L"modules.json"),
        joinPath(dataRoot(), L"modules.json"),
        joinPath(modulesDir(), L"modules.json"),
    };
    for (const std::wstring& path : candidates) {
        if (!fileExists(path)) continue;
        std::string text;
        if (!readFileUtf8(path, text)) continue;
        json::Value root;
        std::string jsonError;
        if (!json::parse(text, root, jsonError)) {
            logLine("WARN modules.json 解析失败 " + narrow(path) + "：" + jsonError);
            continue;
        }
        const json::Value* modules = root.find("modules");
        if (modules == nullptr || !modules->isObject()) continue;
        const json::Value* item = modules->find(name);
        if (item == nullptr || !item->isObject()) continue;
        out.repo = item->stringOr("repo", "");
        out.assetPattern = item->stringOr("assetPattern", "");
        if (!out.repo.empty()) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// 获取层：GitHub Releases（§7）
// ---------------------------------------------------------------------------

struct ReleaseAsset {
    std::string name;
    std::string url;
    std::string digest;
};

struct ReleaseInfo {
    std::string tag;
    std::string commit;
    bool prerelease = false;
    bool draft = false;
    std::vector<ReleaseAsset> assets;
    Version version;
    bool hasVersion = false;
};

std::string apiBase() {
    const char* value = std::getenv("WBM_MOD_API_BASE");
    if (value != nullptr && value[0] != '\0') return std::string(value);
    return "https://api.github.com";
}

std::wstring releaseCachePath(const std::string& repo) {
    std::string key = repo;
    std::replace(key.begin(), key.end(), '/', '_');
    return joinPath(releasesCacheDir(), widen(key) + L".json");
}

bool parseReleases(const json::Value& root, std::vector<ReleaseInfo>& out, std::string& error) {
    if (!root.isArray()) {
        error = errorText(3001, "GitHub Releases 响应格式异常（期望数组）");
        return false;
    }
    out.clear();
    for (const json::Value& item : root.arr) {
        if (!item.isObject()) continue;
        ReleaseInfo release;
        release.tag = item.stringOr("tag_name", "");
        release.draft = item.boolOr("draft", false);
        release.prerelease = item.boolOr("prerelease", false);
        if (release.tag.empty()) continue;

        const std::string commitish = item.stringOr("target_commitish", "");
        if (isHexString(commitish, 40)) release.commit = commitish;

        const json::Value* assets = item.find("assets");
        if (assets != nullptr && assets->isArray()) {
            for (const json::Value& asset : assets->arr) {
                if (!asset.isObject()) continue;
                ReleaseAsset entry;
                entry.name = asset.stringOr("name", "");
                entry.url = asset.stringOr("browser_download_url", "");
                const json::Value* digest = asset.find("digest");
                if (digest != nullptr && digest->isString()) entry.digest = digest->str;
                if (!entry.name.empty() && !entry.url.empty()) {
                    release.assets.push_back(entry);
                }
            }
        }

        release.hasVersion = parseVersion(release.tag, release.version);
        out.push_back(std::move(release));
    }
    return true;
}

bool fetchReleases(const std::string& repo, std::vector<ReleaseInfo>& out, std::string& error) {
    ensureDirectory(releasesCacheDir());
    const std::wstring cachePath = releaseCachePath(repo);

    std::string etag;
    json::Value cachedData;
    bool hasCachedData = false;
    unsigned long long fetchedAt = 0;

    if (fileExists(cachePath)) {
        std::string text;
        if (readFileUtf8(cachePath, text)) {
            json::Value cache;
            std::string jsonError;
            if (json::parse(text, cache, jsonError)) {
                etag = cache.stringOr("etag", "");
                fetchedAt = static_cast<unsigned long long>(cache.intOr("fetchedAt", 0));
                const json::Value* data = cache.find("data");
                if (data != nullptr && data->isArray()) {
                    cachedData = *data;
                    hasCachedData = true;
                }
            }
        }
    }

    const unsigned long long now = nowUnixSeconds();
    if (hasCachedData && fetchedAt > 0 && now >= fetchedAt &&
        now - fetchedAt < kReleaseCacheTtlSeconds) {
        return parseReleases(cachedData, out, error);
    }

    HttpOptions options;
    options.userAgent = std::string("WebsiteBlockerManager/") + kToolVersion;
    options.headers.emplace_back("Accept", "application/vnd.github+json");
    options.headers.emplace_back("X-GitHub-Api-Version", "2022-11-28");
    if (!etag.empty()) options.headers.emplace_back("If-None-Match", etag);
    if (const char* token = std::getenv("GITHUB_TOKEN")) {
        if (token[0] != '\0') {
            options.headers.emplace_back("Authorization", std::string("Bearer ") + token);
        }
    }

    const std::wstring url = widen(apiBase() + "/repos/" + repo + "/releases?per_page=100");
    HttpResult response = httpGetWith(url, options, 30000);
    if (!response.ok) {
        error = errorText(3002, "请求 GitHub Releases 失败：" + response.error);
        if (hasCachedData) {
            logLine("WARN 使用过期缓存 " + repo + "：" + response.error);
            return parseReleases(cachedData, out, error);
        }
        return false;
    }

    if (response.status == 304 && hasCachedData) {
        return parseReleases(cachedData, out, error);
    }
    if (response.status == 403 || response.status == 429) {
        error = errorText(3001, "GitHub API 限流或拒绝访问（HTTP " +
                                    std::to_string(response.status) +
                                    "），可设置 GITHUB_TOKEN 提高配额");
        return false;
    }
    if (response.status == 404) {
        error = errorText(3002, "仓库或发布不存在（404）：" + repo);
        return false;
    }
    if (response.status != 200) {
        error = errorText(3002, "GitHub API 返回 HTTP " + std::to_string(response.status));
        return false;
    }

    json::Value root;
    std::string jsonError;
    if (!json::parse(response.body, root, jsonError)) {
        error = errorText(3001, "GitHub Releases 响应解析失败：" + jsonError);
        return false;
    }

    json::Value cache = json::Value::makeObject();
    cache.set("etag", response.etag);
    cache.set("fetchedAt", static_cast<long long>(now));
    cache.set("data", root);
    writeFileUtf8(cachePath, json::dump(cache, 0));

    return parseReleases(root, out, error);
}

bool chooseRelease(const std::vector<ReleaseInfo>& releases, const std::string& wantVersion,
                   ReleaseInfo& out, std::string& error) {
    if (!wantVersion.empty()) {
        Version wanted;
        if (!parseVersion(wantVersion, wanted)) {
            error = errorText(1002, "目标版本不是合法 semver：" + wantVersion);
            return false;
        }
        for (const ReleaseInfo& release : releases) {
            if (release.draft) continue;
            if (release.hasVersion && compareVersion(release.version, wanted) == 0) {
                out = release;
                return true;
            }
        }
        error = errorText(3002, "未找到版本为 " + wantVersion + " 的 Release");
        return false;
    }

    const ReleaseInfo* best = nullptr;
    for (const ReleaseInfo& release : releases) {
        if (release.draft || release.prerelease) continue;
        if (!release.hasVersion || !isStableVersion(release.version)) continue;
        if (best == nullptr || compareVersion(release.version, best->version) > 0) {
            best = &release;
        }
    }
    if (best == nullptr) {
        error = errorText(3002, "仓库中没有可用的稳定版本 Release");
        return false;
    }
    out = *best;
    return true;
}

bool chooseAsset(const ReleaseInfo& release, const std::string& pattern, ReleaseAsset& out,
                 std::string& error) {
    const std::string version = normalizeTag(release.tag);

    if (!pattern.empty()) {
        std::string wanted = pattern;
        const std::string placeholder = "{version}";
        size_t pos = wanted.find(placeholder);
        while (pos != std::string::npos) {
            wanted.replace(pos, placeholder.size(), version);
            pos = wanted.find(placeholder, pos + version.size());
        }
        for (const ReleaseAsset& asset : release.assets) {
            if (toLower(asset.name) == toLower(wanted)) {
                out = asset;
                return true;
            }
        }
        error = errorText(3002, "Release " + release.tag + " 中缺少资产：" + wanted);
        return false;
    }

    const ReleaseAsset* fallback = nullptr;
    for (const ReleaseAsset& asset : release.assets) {
        if (!endsWithNoCase(asset.name, ".zip")) continue;
        if (asset.name.find(version) != std::string::npos) {
            out = asset;
            return true;
        }
        if (fallback == nullptr) fallback = &asset;
    }
    if (fallback != nullptr) {
        out = *fallback;
        return true;
    }
    error = errorText(3002, "Release " + release.tag + " 中没有 .zip 资产");
    return false;
}

// ---------------------------------------------------------------------------
// 下载与解压
// ---------------------------------------------------------------------------

bool ensureAssetCached(const ReleaseAsset& asset, const std::string& expectedSha,
                       std::wstring& finalPath, std::string& actualSha, std::string& error) {
    ensureDirectory(assetsCacheDir());

    std::string key = expectedSha;
    if (key.empty()) {
        key = asset.name;
        std::replace(key.begin(), key.end(), '/', '_');
        std::replace(key.begin(), key.end(), '\\', '_');
    }
    finalPath = joinPath(assetsCacheDir(), widen(key));

    if (fileExists(finalPath)) {
        if (!expectedSha.empty()) {
            std::string hashError;
            if (sha256File(finalPath, actualSha, hashError) && actualSha == expectedSha) {
                std::cout << "  缓存命中: " << narrow(finalPath) << "\n";
                return true;
            }
            DeleteFileW(finalPath.c_str());
        } else {
            actualSha.clear();
            std::cout << "  缓存命中: " << narrow(finalPath) << "\n";
            return true;
        }
    }

    const std::wstring partPath = finalPath + L".part";
    std::cout << "  下载: " << asset.url << "\n";

    HttpOptions options;
    options.userAgent = std::string("WebsiteBlockerManager/") + kToolVersion;
    HttpDownloadResult result = httpDownloadToFile(widen(asset.url), partPath, options, 300000);
    if (!result.ok) {
        DeleteFileW(partPath.c_str());
        error = errorText(3002, "下载资产失败：" + result.error);
        return false;
    }

    std::string hashError;
    if (!sha256File(partPath, actualSha, hashError)) {
        DeleteFileW(partPath.c_str());
        error = errorText(3003, "无法计算资产哈希：" + hashError);
        return false;
    }

    if (!expectedSha.empty() && actualSha != expectedSha) {
        DeleteFileW(partPath.c_str());
        error = errorText(3003, "资产哈希校验失败（期望 " + expectedSha + "，实际 " + actualSha + "）");
        return false;
    }

    if (!MoveFileExW(partPath.c_str(), finalPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(partPath.c_str());
        error = errorText(3002, "无法保存已下载资产，错误码 " + std::to_string(GetLastError()));
        return false;
    }
    std::cout << "  资产 SHA-256: " << actualSha << "\n";
    return true;
}

bool validateArchiveEntry(const std::string& rawEntry, std::string& reason) {
    std::string entry = rawEntry;
    while (!entry.empty() && (entry.back() == '\r' || entry.back() == '\n')) entry.pop_back();
    if (entry.empty() || entry == ".") return true;

    std::replace(entry.begin(), entry.end(), '\\', '/');
    if (entry[0] == '/') {
        reason = "压缩包包含绝对路径：" + entry;
        return false;
    }
    if (entry.size() >= 2 && entry[1] == ':') {
        reason = "压缩包包含盘符路径：" + entry;
        return false;
    }

    size_t start = 0;
    while (start <= entry.size()) {
        const size_t slash = entry.find('/', start);
        const std::string part =
            entry.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (part == "..") {
            reason = "压缩包包含越界路径：" + entry;
            return false;
        }
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return true;
}

bool flattenSingleRoot(const std::wstring& staging) {
    if (fileExists(joinPath(staging, L"manifest.json"))) return true;

    const std::vector<std::wstring> dirs = listSubdirectories(staging);
    const std::vector<std::wstring> entries = listEntries(staging);
    if (dirs.size() != 1 || entries.size() != 1) return true;

    const std::wstring root = joinPath(staging, dirs[0]);
    if (!fileExists(joinPath(root, L"manifest.json"))) return true;

    const std::wstring temp = joinPath(staging, L"__wbm_flatten");
    if (!MoveFileW(root.c_str(), temp.c_str())) return true;

    bool moved = true;
    for (const std::wstring& name : listEntries(temp)) {
        if (!MoveFileW(joinPath(temp, name).c_str(), joinPath(staging, name).c_str())) {
            moved = false;
        }
    }
    if (moved) RemoveDirectoryW(temp.c_str());
    logLine("INFO 解压目录仅含单层目录，已提升内容 " + narrow(staging));
    return moved;
}

bool extractArchive(const std::wstring& archive, const std::wstring& stagingDir,
                    std::string& error) {
    const std::wstring tar = systemTarPath();
    if (tar.empty() || !fileExists(tar)) {
        error = errorText(4003, "系统缺少 tar.exe（需要 Windows 10 1803 及以上）");
        return false;
    }

    if (!ensureDirectory(stagingDir)) {
        error = errorText(4003, "无法创建解压目录：" + narrow(stagingDir));
        return false;
    }

    const std::wstring listFile = joinPath(tempDir(), L"wbm_mod_tar_list.txt");
    DWORD exitCode = 1;
    if (!runProcess(quoteArg(tar) + L" -tf " + quoteArg(archive), std::wstring(), listFile,
                    exitCode, error)) {
        return false;
    }

    std::string listing;
    readFileUtf8(listFile, listing);
    DeleteFileW(listFile.c_str());

    if (exitCode != 0) {
        error = errorText(4003, "读取压缩包目录失败（tar 退出码 " + std::to_string(exitCode) + "）");
        return false;
    }

    // zip slip 防护：解压前逐条目校验（§7）
    size_t start = 0;
    size_t lineCount = 0;
    while (start <= listing.size()) {
        const size_t newline = listing.find('\n', start);
        const std::string line = listing.substr(
            start, newline == std::string::npos ? std::string::npos : newline - start);
        std::string reason;
        if (!validateArchiveEntry(line, reason)) {
            error = errorText(4002, reason);
            return false;
        }
        if (!line.empty() && line != "\r") ++lineCount;
        if (newline == std::string::npos) break;
        start = newline + 1;
    }
    if (lineCount > 20000) {
        error = errorText(4002, "压缩包条目过多（" + std::to_string(lineCount) + "）");
        return false;
    }

    if (!runProcess(quoteArg(tar) + L" -xf " + quoteArg(archive) + L" -C " +
                        quoteArg(stagingDir),
                    std::wstring(), std::wstring(), exitCode, error)) {
        return false;
    }
    if (exitCode != 0) {
        error = errorText(4003, "解压失败（tar 退出码 " + std::to_string(exitCode) + "）");
        return false;
    }

    unsigned long long totalBytes = 0;
    std::wstring badPath;
    size_t entries = 0;
    if (!inspectTree(stagingDir, totalBytes, badPath, entries)) {
        error = errorText(4002, "压缩包包含符号链接/硬链接：" + narrow(badPath));
        return false;
    }
    if (totalBytes > kMaxExtractBytes) {
        error = errorText(4002, "解压后体积超出上限（" + std::to_string(totalBytes) + " 字节）");
        return false;
    }
    return true;
}

// 失败清理：删除 staging；若模块目录只剩空壳则一并删除（不碰已有 active）
void cleanupStaging(const std::wstring& dir) {
    removeDirectoryRecursive(joinPath(dir, L"staging"));
    RemoveDirectoryW(dir.c_str());
}

bool swapActive(const std::wstring& dir, std::string& error) {
    const std::wstring active = joinPath(dir, L"active");
    const std::wstring staging = joinPath(dir, L"staging");
    const std::wstring previous = joinPath(dir, L"previous");

    if (pathExists(previous)) removeDirectoryRecursive(previous);

    if (pathExists(active)) {
        bool moved = false;
        for (int attempt = 0; attempt < 3; ++attempt) {
            if (MoveFileExW(active.c_str(), previous.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                moved = true;
                break;
            }
            Sleep(200);
        }
        if (!moved) {
            error = errorText(4001, "当前版本目录被占用，无法替换（请先停止模块进程）");
            return false;
        }
    }

    bool swapped = false;
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (MoveFileExW(staging.c_str(), active.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            swapped = true;
            break;
        }
        Sleep(200);
    }
    if (!swapped) {
        if (pathExists(previous)) {
            MoveFileExW(previous.c_str(), active.c_str(), MOVEFILE_REPLACE_EXISTING);
        }
        error = errorText(4003, "替换 active 目录失败（文件可能被占用）");
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// 运行态登记：安装/更新/移除前跨进程停止正在运行的模块（§9 第 6 步）
// ---------------------------------------------------------------------------

std::wstring runtimeStatePath(const std::string& name) {
    return joinPath(moduleDir(name), L".runtime.json");
}

// 命名停止事件：mod run 创建并等待，其它命令打开后 SetEvent 触发优雅停止
std::wstring stopEventName(const std::string& name) {
    return L"Local\\WebsiteBlocker.manager.stop." + widen(name);
}

struct RuntimeStateInfo {
    bool present = false;
    unsigned long pid = 0;
    std::string eventName;
    std::vector<std::string> args;  // mod run 透传参数，更新后用于自动重启
};

bool readRuntimeState(const std::string& name, RuntimeStateInfo& out) {
    out = RuntimeStateInfo();
    std::string text;
    if (!readFileUtf8(runtimeStatePath(name), text)) return false;
    json::Value root;
    std::string jsonError;
    if (!json::parse(text, root, jsonError) || !root.isObject()) return false;
    out.present = true;
    out.pid = static_cast<unsigned long>(root.intOr("pid", 0));
    out.eventName = root.stringOr("event", "");
    if (const json::Value* args = root.find("args")) {
        if (args->isArray()) {
            for (const json::Value& item : args->arr) {
                if (item.isString()) out.args.push_back(item.str);
            }
        }
    }
    return true;
}

void writeRuntimeState(const std::string& name, unsigned long pid,
                       const std::vector<std::string>& args) {
    json::Value root = json::Value::makeObject();
    root.set("schemaVersion", 1LL);
    root.set("pid", static_cast<long long>(pid));
    root.set("event", narrow(stopEventName(name)));
    root.set("startedAt", nowUtcString());
    json::Value list = json::Value::makeArray();
    for (const std::string& arg : args) list.arr.push_back(json::Value::makeString(arg));
    root.set("args", list);
    ensureDirectory(moduleDir(name));
    writeFileUtf8(runtimeStatePath(name), json::dump(root, 2));
}

void clearRuntimeState(const std::string& name) {
    DeleteFileW(runtimeStatePath(name).c_str());
}

// 停止正在运行的模块：返回 true 表示可以安全替换（未运行或已停止）
bool stopRunningModule(const std::string& name, bool force, bool& wasRunning,
                       std::vector<std::string>& savedArgs, std::string& error) {
    wasRunning = false;
    savedArgs.clear();

    RuntimeStateInfo info;
    if (!readRuntimeState(name, info) || !info.present) return true;

    HANDLE process = nullptr;
    if (info.pid != 0) {
        process = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, info.pid);
    }
    const bool alive =
        process != nullptr && WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
    if (!alive) {
        if (process != nullptr) CloseHandle(process);
        clearRuntimeState(name);  // 清理被强杀 / 已退出留下的陈旧登记
        return true;
    }

    wasRunning = true;
    savedArgs = info.args;
    std::cout << "检测到模块正在运行（PID " << info.pid << "），先停止再继续\n";

    if (!info.eventName.empty()) {
        HANDLE stopEvent =
            OpenEventW(EVENT_MODIFY_STATE, FALSE, widen(info.eventName).c_str());
        if (stopEvent != nullptr) {
            SetEvent(stopEvent);
            CloseHandle(stopEvent);
        } else {
            logLine("WARN 停止事件不可用，将等待宿主自行退出：" + name);
        }
    }

    // 宿主收到请求后走 SHUTDOWN → 等 5s → TerminateJobObject
    const DWORD wait = WaitForSingleObject(process, 12000);
    CloseHandle(process);
    if (wait == WAIT_OBJECT_0) {
        for (int i = 0; i < 20 && fileExists(runtimeStatePath(name)); ++i) Sleep(50);
        return true;
    }

    if (!force) {
        error = errorText(4001, "模块仍在运行且未响应停止请求，可使用 --force 强制终止：" + name);
        return false;
    }

    HANDLE victim = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, info.pid);
    if (victim == nullptr) {
        error = errorText(4001, "无法打开模块进程以强制终止（PID " +
                                    std::to_string(info.pid) + "）");
        return false;
    }
    TerminateProcess(victim, 1);
    WaitForSingleObject(victim, 3000);
    CloseHandle(victim);
    for (int i = 0; i < 40 && fileExists(runtimeStatePath(name)); ++i) Sleep(50);
    clearRuntimeState(name);
    return true;
}

// 更新后恢复运行态：以相同参数分离启动 manager mod run
bool relaunchModule(const std::string& name, const std::vector<std::string>& args,
                    std::string& error) {
    const std::wstring exeDir = getExeDir();
    const std::wstring manager = joinPath(exeDir, L"manager.exe");
    if (!fileExists(manager)) {
        error = "找不到 manager.exe，无法自动重启模块";
        return false;
    }

    std::wstring command = quoteArg(manager) + L" mod run " + quoteArg(widen(name));
    if (!args.empty()) {
        command += L" --";  // 模块参数必须放在 -- 之后
        for (const std::string& arg : args) {
            command += L" ";
            command += quoteArg(widen(arg));
        }
    }
    std::vector<wchar_t> buffer(command.begin(), command.end());
    buffer.push_back(L'\0');

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(manager.c_str(), buffer.data(), nullptr, nullptr, FALSE,
                        DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP, nullptr, exeDir.c_str(),
                        &startup, &info)) {
        error = "启动模块进程失败（" + std::to_string(GetLastError()) + "）";
        return false;
    }
    CloseHandle(info.hThread);
    CloseHandle(info.hProcess);
    std::cout << "已重新启动模块: " << name << "（PID " << info.dwProcessId << "）\n";
    return true;
}

// ---------------------------------------------------------------------------
// 安装事务（§9）
// ---------------------------------------------------------------------------

struct InstallOptions {
    std::string repo;
    bool force = false;
    bool forceInsecure = false;
    std::string sha256;
};

bool resolveRepo(const std::string& name, const InstallOptions& options, const StateDoc& state,
                 std::string& repo, std::string& error) {
    if (!options.repo.empty()) {
        if (!isRepoValid(options.repo)) {
            error = errorText(3002, "--repo 需为 owner/repo 形式：" + options.repo);
            return false;
        }
        repo = options.repo;
        return true;
    }

    const auto found = state.modules.find(name);
    if (found != state.modules.end() && !found->second.repo.empty()) {
        repo = found->second.repo;
        return true;
    }

    ModuleMapping mapping;
    if (loadModuleMapping(name, mapping) && !mapping.repo.empty()) {
        repo = mapping.repo;
        return true;
    }

    error = errorText(3002, "未指定来源仓库：请加 --repo owner/repo，或在 modules.json 中配置 " + name);
    return false;
}

int installModule(const std::string& name, const std::string& wantVersion,
                  const InstallOptions& options) {
    if (!isModuleNameValid(name)) {
        return fail(1002, "模块名非法（需匹配 [a-z0-9][a-z0-9-_]*）：" + name);
    }

    StateLock lock;
    std::string error;
    if (!lock.acquire(20000, error)) return fail(6001, error);

    StateDoc state;
    if (!loadState(state, error)) return fail(6002, error);

    std::string repo;
    if (!resolveRepo(name, options, state, repo, error)) return fail(3002, error);

    std::cout << "模块: " << name << "\n仓库: " << repo << "\n";

    std::vector<ReleaseInfo> releases;
    if (!fetchReleases(repo, releases, error)) return fail(3001, error);

    ReleaseInfo release;
    if (!chooseRelease(releases, wantVersion, release, error)) return fail(3002, error);

    ModuleMapping mapping;
    loadModuleMapping(name, mapping);
    ReleaseAsset asset;
    if (!chooseAsset(release, mapping.assetPattern, asset, error)) return fail(3002, error);

    const std::string targetVersion = normalizeTag(release.tag);
    std::cout << "目标版本: " << targetVersion << "\n资产: " << asset.name << "\n";

    const auto existing = state.modules.find(name);
    if (existing != state.modules.end() && !existing->second.version.empty()) {
        Version installed;
        if (parseVersion(existing->second.version, installed)) {
            const int cmp = compareVersion(installed, release.version);
            if (cmp == 0 && !options.force) {
                std::cout << "已安装相同版本 " << targetVersion << "，使用 --force 可强制重装\n";
                return 0;
            }
            if (cmp > 0 && !options.force) {
                return fail(2001, "目标版本 " + targetVersion + " 低于已安装版本 " +
                                      existing->second.version + "，需加 --force 才能降级");
            }
        }
    }

    // 完整性：GitHub digest 优先，其次 --sha256（§7 / §12）
    std::string expectedSha;
    const std::string lowerDigest = toLower(asset.digest);
    if (startsWith(lowerDigest, "sha256:")) {
        expectedSha = lowerDigest.substr(7);
    } else if (!options.sha256.empty()) {
        expectedSha = toLower(options.sha256);
    }
    if (!expectedSha.empty() && !isHexString(expectedSha, 64)) {
        return fail(3003, "--sha256 需为 64 位十六进制");
    }
    if (expectedSha.empty()) {
        if (!options.forceInsecure) {
            return fail(3003, "该资产没有可用的 sha256 摘要（GitHub digest 缺失），"
                              "请提供 --sha256 <hex>，或显式使用 --force-insecure");
        }
        std::cout << "警告: 未校验资产完整性（--force-insecure）\n";
    }

    std::wstring assetPath;
    std::string actualSha;
    if (!ensureAssetCached(asset, expectedSha, assetPath, actualSha, error)) {
        return fail(3003, error);
    }
    if (expectedSha.empty()) expectedSha = actualSha;

    const std::wstring dir = moduleDir(name);
    const std::wstring stagingDir = joinPath(dir, L"staging");
    if (pathExists(stagingDir)) removeDirectoryRecursive(stagingDir);
    if (!ensureDirectory(stagingDir)) {
        return fail(4003, "无法创建 staging 目录：" + narrow(stagingDir));
    }

    if (!extractArchive(assetPath, stagingDir, error)) {
        cleanupStaging(dir);
        return fail(4002, error);
    }
    flattenSingleRoot(stagingDir);

    Manifest manifest;
    if (!loadManifestFile(joinPath(stagingDir, L"manifest.json"), manifest, error)) {
        cleanupStaging(dir);
        return fail(1001, error);
    }
    if (manifest.name != name) {
        cleanupStaging(dir);
        return fail(1002, "压缩包内 manifest.name（" + manifest.name + "）与目标模块名（" +
                              name + "）不一致");
    }
    if (compareVersion(manifest.version, release.version) != 0) {
        cleanupStaging(dir);
        return fail(1002, "压缩包内 manifest.version（" + manifest.versionText +
                              "）与目标版本（" + targetVersion + "）不一致");
    }
    if (!fileExists(joinPath(stagingDir, widen(manifest.entry)))) {
        cleanupStaging(dir);
        return fail(1001, "压缩包内缺少入口文件：" + manifest.entry);
    }
    if (manifest.abiVersion != kHostAbiVersion && !options.force) {
        cleanupStaging(dir);
        return fail(2003, "模块 ABI 版本 " + std::to_string(manifest.abiVersion) +
                              " 与宿主 " + std::to_string(kHostAbiVersion) + " 不兼容，"
                              "可加 --force 跳过");
    }

    std::string contentSha;
    if (!computeContentHash(stagingDir, manifest, contentSha, error)) {
        cleanupStaging(dir);
        return fail(1001, error);
    }

    // 替换前先停止正在运行的模块（§9 第 6 步；Windows 文件占用关键）
    bool wasRunning = false;
    std::vector<std::string> previousArgs;
    if (!stopRunningModule(name, options.force, wasRunning, previousArgs, error)) {
        cleanupStaging(dir);
        return fail(4001, error);
    }

    if (!swapActive(dir, error)) {
        cleanupStaging(dir);
        return fail(4003, error);
    }

    ModuleRecord record;
    if (existing != state.modules.end()) record = existing->second;
    record.version = targetVersion;
    record.scope = "user";
    record.managed = (record.managed == "pinned") ? "pinned" : "true";
    record.source = "github";
    record.repo = repo;
    record.commit = release.commit;
    record.tag = release.tag;
    record.assetSha256 = expectedSha;
    record.contentSha256 = contentSha;
    record.installedAt = nowUtcString();
    record.enabled = true;
    state.modules[name] = record;

    if (!saveState(state, error)) {  // state 写入失败时回滚 active
        if (pathExists(joinPath(dir, L"previous"))) {
            removeDirectoryRecursive(joinPath(dir, L"active"));
            MoveFileExW(joinPath(dir, L"previous").c_str(), joinPath(dir, L"active").c_str(),
                        MOVEFILE_REPLACE_EXISTING);
        }
        return fail(6002, error);
    }

    logLine("INFO 安装成功 " + name + " " + targetVersion + " repo=" + repo +
            " asset=" + expectedSha);
    std::cout << "\n安装成功: " << name << " " << targetVersion << "\n"
              << "  目录: " << narrow(joinPath(dir, L"active")) << "\n"
              << "  入口: " << manifest.entry << "\n"
              << "  内容哈希: " << contentSha << "\n";
    if (manifest.abiVersion != kHostAbiVersion) {
        std::cout << "  警告: ABI " << manifest.abiVersion << " 与宿主 " << kHostAbiVersion
                  << " 不兼容（已按 --force 强制安装）\n";
    }

    // 更新前处于运行态 → 更新后自动重启（§9 第 9 步）
    if (wasRunning) {
        std::string restartError;
        if (!relaunchModule(name, previousArgs, restartError)) {
            std::cout << "警告: " << restartError << "，请手动运行 \"manager mod run " << name
                      << "\"\n";
            logLine("WARN 更新后重启模块失败 " + name + "：" + restartError);
        }
    }
    return 0;
}

// ---------------------------------------------------------------------------
// 命令实现
// ---------------------------------------------------------------------------

struct ParsedTarget {
    std::string name;
    std::string version;
};

bool parseTarget(const std::string& spec, ParsedTarget& out) {
    const size_t at = spec.find('@');
    out.name = (at == std::string::npos) ? spec : spec.substr(0, at);
    if (at != std::string::npos) {
        out.version = spec.substr(at + 1);
        if (out.version.empty()) return false;
    }
    return !out.name.empty();
}

std::string managedText(const ModuleRecord* record) {
    if (record == nullptr) return "手动";
    if (record->isPinned()) return "固定";
    return record->isManaged() ? "托管" : "手动";
}

std::string healthText(Health health) {
    switch (health) {
        case Health::Ok: return "正常";
        case Health::Dirty: return "来源变更";
        case Health::Missing: return "文件缺失";
        case Health::Invalid: return "无效";
    }
    return "未知";
}

void printModuleTable(const std::vector<DiscoveredModule>& modules, const StateDoc& state) {
    std::cout << padRight("名称", 24) << padRight("版本", 14) << padRight("托管", 6)
              << padRight("来源", 10) << "状态\n";
    std::cout << std::string(72, '-') << "\n";

    std::map<std::string, bool> seen;
    for (const DiscoveredModule& module : modules) {
        seen[module.name] = true;
        const auto found = state.modules.find(module.name);
        const ModuleRecord* record = (found == state.modules.end()) ? nullptr : &found->second;

        std::string detail;
        const Health health = checkHealth(module, record, detail);
        std::string status = healthText(health);
        if (health != Health::Ok && !detail.empty()) status += "（" + stripCodePrefix(detail) + "）";

        std::cout << padRight(module.name, 24)
                  << padRight(module.recognized ? module.manifest.versionText : "-", 14)
                  << padRight(managedText(record), 6)
                  << padRight(record == nullptr ? "-" : (record->source.empty() ? "-" : record->source), 10)
                  << status << "\n";
    }

    for (const auto& kv : state.modules) {
        if (seen.count(kv.first) != 0) continue;
        std::cout << padRight(kv.first, 24) << padRight(kv.second.version, 14)
                  << padRight(managedText(&kv.second), 6)
                  << padRight(kv.second.source.empty() ? "-" : kv.second.source, 10)
                  << "目录缺失\n";
    }
}

void printModuleJson(const std::vector<DiscoveredModule>& modules, const StateDoc& state) {
    json::Value list = json::Value::makeArray();
    std::map<std::string, bool> seen;

    for (const DiscoveredModule& module : modules) {
        seen[module.name] = true;
        const auto found = state.modules.find(module.name);
        const ModuleRecord* record = (found == state.modules.end()) ? nullptr : &found->second;

        std::string detail;
        const Health health = checkHealth(module, record, detail);

        json::Value item = json::Value::makeObject();
        item.set("name", module.name);
        item.set("version", module.recognized ? module.manifest.versionText : std::string());
        item.set("installed", module.recognized);
        item.set("recognized", module.recognized);
        item.set("managed", record != nullptr && record->isManaged());
        item.set("pinned", record != nullptr && record->isPinned());
        item.set("source", record == nullptr ? std::string() : record->source);
        item.set("scope", record == nullptr ? std::string("user") : record->scope);
        item.set("repo", record == nullptr ? std::string() : record->repo);
        item.set("installedAt", record == nullptr ? std::string() : record->installedAt);
        item.set("enabled", record == nullptr ? true : record->enabled);
        item.set("abiVersion", module.recognized
                                   ? static_cast<long long>(module.manifest.abiVersion)
                                   : 0LL);
        item.set("abiCompatible", module.recognized && module.abiCompatible);
        item.set("health", healthText(health));
        item.set("detail", detail);
        item.set("path", narrow(module.dir));
        list.arr.push_back(std::move(item));
    }

    for (const auto& kv : state.modules) {
        if (seen.count(kv.first) != 0) continue;
        json::Value item = json::Value::makeObject();
        item.set("name", kv.first);
        item.set("version", kv.second.version);
        item.set("installed", false);
        item.set("recognized", false);
        item.set("managed", kv.second.isManaged());
        item.set("pinned", kv.second.isPinned());
        item.set("source", kv.second.source);
        item.set("scope", kv.second.scope);
        item.set("repo", kv.second.repo);
        item.set("installedAt", kv.second.installedAt);
        item.set("enabled", kv.second.enabled);
        item.set("abiVersion", 0LL);
        item.set("abiCompatible", false);
        item.set("health", std::string("目录缺失"));
        item.set("detail", std::string());
        item.set("path", narrow(moduleDir(kv.first)));
        list.arr.push_back(std::move(item));
    }

    json::Value root = json::Value::makeObject();
    root.set("schemaVersion", 1LL);
    root.set("modulesDir", narrow(modulesDir()));
    root.set("modules", list);
    std::cout << json::dump(root, 2) << "\n";
}

int cmdList(const std::vector<std::string>& args) {
    bool asJson = false;
    for (const std::string& arg : args) {
        if (arg == "--json") {
            asJson = true;
        } else if (arg == "-h" || arg == "--help") {
            printHelp();
            return 0;
        } else {
            return fail(1002, "未知参数：" + arg);
        }
    }

    StateLock lock;
    std::string error;
    if (!lock.acquire(20000, error)) return fail(6001, error);

    DiscoveredView view;
    bool changed = false;
    if (!refreshDiscovery(view, changed, error)) return fail(6002, error);

    if (!asJson) {
        std::cout << "模块目录: " << narrow(modulesDir()) << "\n";
        if (view.modules.empty() && view.state.modules.empty()) {
            std::cout << "（暂无模块，使用 manager mod install <名称> 安装）\n";
            return 0;
        }
    }
    if (asJson) {
        printModuleJson(view.modules, view.state);
    } else {
        printModuleTable(view.modules, view.state);
    }
    return 0;
}

int cmdInstall(const std::vector<std::string>& args) {
    if (args.empty()) return fail(1002, "用法: manager mod install <名称>[@版本] [--repo owner/repo]");

    std::string spec;
    InstallOptions options;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg == "--repo") {
            if (i + 1 >= args.size()) return fail(1002, "--repo 缺少参数");
            options.repo = args[++i];
        } else if (arg == "--sha256") {
            if (i + 1 >= args.size()) return fail(1002, "--sha256 缺少参数");
            options.sha256 = args[++i];
        } else if (arg == "--force") {
            options.force = true;
        } else if (arg == "--force-insecure") {
            options.forceInsecure = true;
        } else if (arg == "-h" || arg == "--help") {
            printHelp();
            return 0;
        } else if (startsWith(arg, "--")) {
            return fail(1002, "未知参数：" + arg);
        } else if (spec.empty()) {
            spec = arg;
        } else {
            return fail(1002, "多余的参数：" + arg);
        }
    }
    if (spec.empty()) return fail(1002, "缺少模块名");

    ParsedTarget target;
    if (!parseTarget(spec, target)) return fail(1002, "模块名或版本非法：" + spec);
    return installModule(target.name, target.version, options);
}

int cmdUpdate(const std::vector<std::string>& args) {
    std::string onlyName;
    bool checkOnly = false;
    bool force = false;
    bool forceInsecure = false;

    for (const std::string& arg : args) {
        if (arg == "--check") {
            checkOnly = true;
        } else if (arg == "--force") {
            force = true;
        } else if (arg == "--force-insecure") {
            forceInsecure = true;
        } else if (arg == "-h" || arg == "--help") {
            printHelp();
            return 0;
        } else if (startsWith(arg, "--")) {
            return fail(1002, "未知参数：" + arg);
        } else if (onlyName.empty()) {
            onlyName = arg;
        } else {
            return fail(1002, "多余的参数：" + arg);
        }
    }

    StateDoc state;
    std::vector<DiscoveredModule> modules;
    {
        StateLock lock;
        std::string error;
        if (!lock.acquire(20000, error)) return fail(6001, error);
        DiscoveredView view;
        bool changed = false;
        if (!refreshDiscovery(view, changed, error)) return fail(6002, error);
        state = view.state;
        modules = view.modules;
    }
    (void)modules;

    std::vector<std::string> targets;
    if (!onlyName.empty()) {
        const auto found = state.modules.find(onlyName);
        if (found == state.modules.end()) {
            return fail(1001, "模块未安装：" + onlyName);
        }
        if (!found->second.isManaged()) {
            return fail(2001, "模块 " + onlyName +
                                  " 为手动安装，不参与自动更新（可重新 install 转为托管）");
        }
        if (found->second.isPinned()) {
            return fail(2001, "模块 " + onlyName + " 为固定版本，已跳过更新");
        }
        targets.push_back(onlyName);
    } else {
        for (const auto& kv : state.modules) {
            if (kv.second.isManaged() && !kv.second.isPinned()) targets.push_back(kv.first);
        }
        if (targets.empty()) {
            std::cout << "没有需要更新的托管模块\n";
            return 0;
        }
    }

    int exitCode = 0;
    for (const std::string& name : targets) {
        const ModuleRecord record = state.modules[name];
        std::string error;
        std::string repo;
        InstallOptions options;
        options.force = force;
        options.forceInsecure = forceInsecure;

        if (!record.repo.empty()) {
            repo = record.repo;
        } else {
            ModuleMapping mapping;
            if (loadModuleMapping(name, mapping)) repo = mapping.repo;
        }
        if (repo.empty()) {
            std::cout << "[" << name << "] 跳过：未知仓库（state 缺少 provenance.repo）\n";
            continue;
        }

        std::vector<ReleaseInfo> releases;
        if (!fetchReleases(repo, releases, error)) {
            std::cout << "[" << name << "] " << error << "\n";
            exitCode = 1;
            continue;
        }
        ReleaseInfo release;
        if (!chooseRelease(releases, std::string(), release, error)) {
            std::cout << "[" << name << "] " << error << "\n";
            exitCode = 1;
            continue;
        }

        Version installed;
        const bool hasInstalled = parseVersion(record.version, installed);
        const int cmp = hasInstalled ? compareVersion(installed, release.version) : -1;

        if (hasInstalled && cmp == 0) {
            std::cout << "[" << name << "] 已是最新版本 " << record.version << "\n";
            continue;
        }
        if (hasInstalled && cmp > 0 && !force) {
            std::cout << "[" << name << "] 远程版本 " << normalizeTag(release.tag)
                      << " 低于已安装 " << record.version << "，跳过（--force 可降级）\n";
            continue;
        }

        std::cout << "[" << name << "] 发现新版本 " << normalizeTag(release.tag)
                  << "（已安装 " << (hasInstalled ? record.version : std::string("未记录")) << "）\n";
        if (checkOnly) continue;

        const int code = installModule(name, normalizeTag(release.tag), options);
        if (code != 0) exitCode = code;
    }
    return exitCode;
}

int cmdRemove(const std::vector<std::string>& args) {
    std::string name;
    bool force = false;
    for (const std::string& arg : args) {
        if (arg == "-h" || arg == "--help") {
            printHelp();
            return 0;
        } else if (arg == "--force") {
            force = true;
        } else if (startsWith(arg, "--")) {
            return fail(1002, "未知参数：" + arg);
        } else if (name.empty()) {
            name = arg;
        } else {
            return fail(1002, "多余的参数：" + arg);
        }
    }
    if (name.empty()) return fail(1002, "用法: manager mod remove <名称> [--force]");

    StateLock lock;
    std::string error;
    if (!lock.acquire(20000, error)) return fail(6001, error);

    StateDoc state;
    if (!loadState(state, error)) return fail(6002, error);

    const std::wstring dir = moduleDir(name);
    const bool dirExists = pathExists(dir);
    const bool inState = state.modules.find(name) != state.modules.end();
    if (!dirExists && !inState) {
        return fail(1001, "模块未安装：" + name);
    }

    // 移除前先停止正在运行的模块，避免文件占用
    bool wasRunning = false;
    std::vector<std::string> savedArgs;
    {
        std::string stopError;
        if (!stopRunningModule(name, force, wasRunning, savedArgs, stopError)) {
            return fail(4001, stopError);
        }
        (void)wasRunning;
        (void)savedArgs;
    }

    if (dirExists) {
        bool removed = false;
        for (int attempt = 0; attempt < 3; ++attempt) {
            if (removeDirectoryRecursive(dir)) {
                removed = true;
                break;
            }
            Sleep(300);
        }
        if (!removed) {
            return fail(4001, "删除模块目录失败（文件可能被占用）：" + narrow(dir));
        }
    }

    if (inState) {
        state.modules.erase(name);
        if (!saveState(state, error)) return fail(6002, error);
    }

    logLine("INFO 已移除模块 " + name);
    std::cout << "已移除模块: " << name << "\n";
    return 0;
}

int cmdVerify(const std::vector<std::string>& args) {
    std::string name;
    for (const std::string& arg : args) {
        if (arg == "-h" || arg == "--help") {
            printHelp();
            return 0;
        } else if (startsWith(arg, "--")) {
            return fail(1002, "未知参数：" + arg);
        } else if (name.empty()) {
            name = arg;
        } else {
            return fail(1002, "多余的参数：" + arg);
        }
    }
    if (name.empty()) return fail(1002, "用法: manager mod verify <名称>");

    StateLock lock;
    std::string error;
    if (!lock.acquire(20000, error)) return fail(6001, error);

    DiscoveredView view;
    bool changed = false;
    if (!refreshDiscovery(view, changed, error)) return fail(6002, error);

    const DiscoveredModule* module = nullptr;
    for (const DiscoveredModule& candidate : view.modules) {
        if (candidate.name == name) {
            module = &candidate;
            break;
        }
    }
    const auto found = view.state.modules.find(name);
    const ModuleRecord* record = (found == view.state.modules.end()) ? nullptr : &found->second;

    if (module == nullptr) {
        return fail(1001, "模块目录不存在：" + narrow(moduleDir(name)));
    }

    std::cout << "校验模块: " << name << "\n";
    if (!module->recognized) {
        std::cout << "  结果: 失败\n  原因: " << module->reason << "\n";
        return 1;
    }

    std::cout << "  版本      : " << module->manifest.versionText << "\n";
    std::cout << "  入口      : " << module->manifest.entry << "（存在）\n";

    std::cout << "  ABI       : " << module->manifest.abiVersion << " / 宿主 " << kHostAbiVersion
              << (module->abiCompatible ? "（兼容）" : "（不兼容）") << "\n";

    bool ok = true;
    if (record == nullptr) {
        std::cout << "  内容哈希  : 未记录（手动模块）\n";
    } else {
        std::string hashError;
        std::string hex;
        if (!computeContentHash(joinPath(module->dir, L"active"), module->manifest, hex, hashError)) {
            std::cout << "  内容哈希  : 计算失败 - " << hashError << "\n";
            ok = false;
        } else if (record->contentSha256.empty()) {
            std::cout << "  内容哈希  : " << hex << "（无基线）\n";
        } else if (toLower(record->contentSha256) == hex) {
            std::cout << "  内容哈希  : 一致 " << hex << "\n";
        } else {
            std::cout << "  内容哈希  : 不一致\n    基线: " << record->contentSha256
                      << "\n    实际: " << hex << "\n";
            ok = false;
        }
    }

    std::cout << "  结果      : " << (ok ? "通过" : "失败") << "\n";
    logLine(std::string("INFO verify ") + name + (ok ? " ok" : " failed"));
    return ok ? 0 : 1;
}

// ---------------------------------------------------------------------------
// 运行（M2 运行时：Job Object + 命名管道 IPC + 崩溃监控）
// ---------------------------------------------------------------------------

std::atomic<bool> g_runInterrupted{false};

BOOL WINAPI runCtrlHandler(DWORD type) {
    if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT || type == CTRL_CLOSE_EVENT) {
        g_runInterrupted.store(true);
        return TRUE;
    }
    return FALSE;
}

std::string hexCode(DWORD code) {
    char buffer[16] = {0};
    std::snprintf(buffer, sizeof(buffer), "0x%08X", static_cast<unsigned int>(code));
    return std::string(buffer);
}

std::string moduleEventText(const wbm::run::ModuleEvent& event) {
    switch (event.kind) {
        case wbm::run::EventKind::Started:
            return "[启动] 进程 PID " + std::to_string(event.pid) + "，管道 " + event.detail;
        case wbm::run::EventKind::Ready:
            return "[握手] 成功，管道已连接";
        case wbm::run::EventKind::ModuleEvent:
            if (!event.detail.empty()) return "[事件] " + event.detail + " " + event.payload;
            return "[事件] " + event.payload;
        case wbm::run::EventKind::Exited:
            return "[退出] 退出码 " + std::to_string(event.exitCode) + "（正常退出）";
        case wbm::run::EventKind::Crashed:
            return "[崩溃 5003] 模块异常退出，退出码 " + std::to_string(event.exitCode) + " (" +
                   hexCode(event.exitCode) + ")";
        case wbm::run::EventKind::Stopped:
            return "[停止] 模块已停止，退出码 " + std::to_string(event.exitCode);
        case wbm::run::EventKind::HandshakeFailed:
            return "[错误 5002] " + event.detail;
        case wbm::run::EventKind::Hung:
            return "[错误 5002] " + event.detail;
        case wbm::run::EventKind::PipeError:
            return "[错误 5002] 管道异常：" + event.detail;
        case wbm::run::EventKind::Restarting:
            return "[重启] " + event.detail;
        case wbm::run::EventKind::RestartExhausted:
            return "[崩溃超限 5003] " + event.detail;
        case wbm::run::EventKind::RestartFailed:
            return "[错误 5001] " + event.detail;
    }
    return "[事件] 未知";
}

int cmdRun(const std::vector<std::string>& args) {
    std::string name;
    std::vector<std::wstring> moduleArgs;
    wbm::run::RestartPolicy policy;  // 默认：最多 3 次 / 5 分钟窗口 / 间隔 1 秒
    bool passthrough = false;

    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (!passthrough && arg == "--") {
            passthrough = true;
            continue;
        }
        if (passthrough) {
            moduleArgs.push_back(widen(arg));
            continue;
        }
        if (arg == "-h" || arg == "--help") {
            printHelp();
            return 0;
        }
        if (arg == "--no-restart") {
            policy.maxRestarts = 0;
            continue;
        }
        if (arg == "--restart" || arg == "--restart-attempts") {
            if (i + 1 >= args.size()) return fail(1002, arg + " 缺少次数");
            const long value = std::strtol(args[++i].c_str(), nullptr, 10);
            if (value < 0 || value > 100) return fail(1002, "重启次数需在 0-100 之间");
            policy.maxRestarts = static_cast<int>(value);
            continue;
        }
        if (arg == "--restart-window") {
            if (i + 1 >= args.size()) return fail(1002, "--restart-window 缺少秒数");
            const long value = std::strtol(args[++i].c_str(), nullptr, 10);
            if (value < 1 || value > 86400) return fail(1002, "重启窗口需在 1-86400 秒之间");
            policy.windowMs = static_cast<unsigned>(value) * 1000u;
            continue;
        }
        if (arg == "--restart-delay") {
            if (i + 1 >= args.size()) return fail(1002, "--restart-delay 缺少毫秒数");
            const long value = std::strtol(args[++i].c_str(), nullptr, 10);
            if (value < 0 || value > 600000) return fail(1002, "重启间隔需在 0-600000 毫秒之间");
            policy.delayMs = static_cast<unsigned>(value);
            continue;
        }
        if (!arg.empty() && arg[0] == '-') return fail(1002, "未知参数：" + arg);
        if (!name.empty()) return fail(1002, "多余的参数：" + arg + "（模块参数请放在 -- 之后）");
        name = arg;
    }
    if (name.empty()) return fail(1002, "用法: manager mod run <名称> [选项] [-- <模块参数>]");
    if (!isModuleNameValid(name)) return fail(1002, "模块名非法：" + name);

    const std::wstring activeDir = joinPath(moduleDir(name), L"active");
    Manifest manifest;
    std::string error;
    if (!loadManifestFile(joinPath(activeDir, L"manifest.json"), manifest, error)) {
        return fail(1001, error);
    }
    if (manifest.name != name) {
        return fail(1002, "manifest.name（" + manifest.name + "）与目录名（" + name + "）不一致");
    }
    if (manifest.abiVersion != kHostAbiVersion) {
        return fail(1002, "ABI 不兼容：模块 " + std::to_string(manifest.abiVersion) + "，宿主 " +
                              std::to_string(kHostAbiVersion));
    }
    const std::wstring exePath = joinPath(activeDir, widen(manifest.entry));
    if (!fileExists(exePath)) return fail(1001, "入口文件不存在：" + manifest.entry);

    std::cout << "模块: " << name << "  版本 " << manifest.versionText << "  ABI "
              << manifest.abiVersion << "\n"
              << "入口: " << narrow(exePath) << "\n";
    if (policy.maxRestarts > 0) {
        std::cout << "重启策略: 最多 " << policy.maxRestarts << " 次 / "
                  << (policy.windowMs / 1000) << " 秒窗口 / 间隔 " << policy.delayMs
                  << " 毫秒\n";
    } else {
        std::cout << "重启策略: 已关闭\n";
    }
    if (!moduleArgs.empty()) {
        std::cout << "参数: " << moduleArgs.size() << " 个（-- 之后）\n";
    }

    CRITICAL_SECTION printLock;
    InitializeCriticalSection(&printLock);
    bool handshakeFailed = false;
    bool restartExhausted = false;
    bool restartFailed = false;
    bool gotExit = false;
    DWORD lastExitCode = 0;
    std::vector<std::string> argTexts;
    for (const std::wstring& arg : moduleArgs) argTexts.push_back(narrow(arg));

    auto callback = [&](const wbm::run::ModuleEvent& event) {
        EnterCriticalSection(&printLock);
        std::cout << moduleEventText(event) << std::endl;
        if (event.kind == wbm::run::EventKind::Started) {
            // 运行态登记：供 install/update/remove 跨进程停止（重启后刷新 PID）
            writeRuntimeState(name, event.pid, argTexts);
        }
        if (event.kind == wbm::run::EventKind::HandshakeFailed) handshakeFailed = true;
        if (event.kind == wbm::run::EventKind::RestartExhausted) restartExhausted = true;
        if (event.kind == wbm::run::EventKind::RestartFailed) restartFailed = true;
        if (event.kind == wbm::run::EventKind::Exited ||
            event.kind == wbm::run::EventKind::Crashed ||
            event.kind == wbm::run::EventKind::Stopped) {
            lastExitCode = event.exitCode;
            gotExit = true;
        }
        LeaveCriticalSection(&printLock);
    };

    g_runInterrupted.store(false);
    SetConsoleCtrlHandler(runCtrlHandler, TRUE);

    // 命名停止事件：其它命令（install/update/remove）打开后 SetEvent 触发优雅停止
    HANDLE externalStop = CreateEventW(nullptr, TRUE, FALSE, stopEventName(name).c_str());
    if (externalStop != nullptr) ResetEvent(externalStop);

    int result = 0;
    {
        wbm::run::RuntimeHost host(callback);
        wbm::run::LaunchSpec spec;
        spec.name = name;
        spec.exePath = exePath;
        spec.workDir = activeDir;
        spec.args = moduleArgs;
        spec.console = manifest.console;
        spec.restart = policy;

        if (!host.start(spec, error)) {
            if (externalStop != nullptr) CloseHandle(externalStop);
            SetConsoleCtrlHandler(runCtrlHandler, FALSE);
            return fail(5001, error);
        }

        if (host.waitForReady(name, wbm::ipc::kHandshakeTimeoutMs + 2000)) {
            wbm::run::RequestResult ping = host.request(name, "ping", "{}", 5000);
            if (ping.transportOk && ping.ok) {
                std::cout << "[请求] ping -> " << ping.resultJson << std::endl;
            } else if (ping.timedOut) {
                std::cout << "[错误 5002] ping 请求超时" << std::endl;
                result = 1;
            } else if (ping.transportOk) {
                std::cout << "[错误 5002] ping 返回失败：code=" << ping.errorCode << " "
                          << ping.errorMessage << std::endl;
                result = 1;
            } else {
                // 模块可能在握手后立即退出，具体原因由退出事件给出
                std::cout << "[提示] ping 未完成：" << ping.detail << std::endl;
            }
        } else {
            result = 1;  // 5002 事件已由回调打印
        }

        // 自动化测试钩子：WBM_RUN_STOP_AFTER_MS 到达后主动停止模块（验证优雅停止路径）
        unsigned long long stopAfterMs = 0;
        if (const char* value = std::getenv("WBM_RUN_STOP_AFTER_MS")) {
            stopAfterMs = std::strtoull(value, nullptr, 10);
        }
        const auto began = std::chrono::steady_clock::now();

        while (host.isSupervised(name)) {
            if (g_runInterrupted.load()) {
                std::cout << "[停止] 收到中断信号，正在停止模块" << std::endl;
                host.stop(name);
                break;
            }
            if (externalStop != nullptr &&
                WaitForSingleObject(externalStop, 0) == WAIT_OBJECT_0) {
                std::cout << "[停止] 收到外部停止请求（安装/更新/移除），正在停止模块"
                          << std::endl;
                host.stop(name);
                break;
            }
            if (stopAfterMs > 0) {
                const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::steady_clock::now() - began)
                                         .count();
                if (static_cast<unsigned long long>(elapsed) >= stopAfterMs) {
                    std::cout << "[停止] 到达设定时间，正在停止模块" << std::endl;
                    host.stop(name);
                    break;
                }
            }
            host.waitForFinished(name, 200);
        }

        // 给监控线程一点时间上报最终事件
        host.waitForFinished(name, 2000);
        DWORD code = 0;
        if (!gotExit && host.exitCodeOf(name, code)) {
            lastExitCode = code;
            gotExit = true;
        }
        host.stopAll();
    }

    clearRuntimeState(name);
    if (externalStop != nullptr) {
        CloseHandle(externalStop);
        externalStop = nullptr;
    }

    DeleteCriticalSection(&printLock);
    SetConsoleCtrlHandler(runCtrlHandler, FALSE);

    if (restartExhausted) {
        std::cout << "[结果] 失败：崩溃超限，模块已禁用（5003）" << std::endl;
        result = 1;
    } else if (restartFailed) {
        std::cout << "[结果] 失败：自动重启失败（5001）" << std::endl;
        result = 1;
    } else if (handshakeFailed) {
        std::cout << "[结果] 失败：模块握手失败（5002）" << std::endl;
        result = 1;
    } else if (gotExit) {
        std::cout << "[结果] 模块退出码 " << lastExitCode << " (" << hexCode(lastExitCode) << ")"
                  << (lastExitCode == 0 ? "，正常" : "，异常") << std::endl;
        if (lastExitCode != 0) result = 1;
    } else {
        std::cout << "[结果] 失败：模块未正常退出" << std::endl;
        result = 1;
    }

    logLine(std::string("INFO run ") + name + " result=" + std::to_string(result));
    return result;
}

int cmdState(const std::vector<std::string>& args) {
    if (args.empty() || args[0] != "dump") {
        return fail(1002, "用法: manager mod state dump");
    }

    StateDoc state;
    std::string error;
    if (!loadState(state, error)) return fail(6002, error);
    if (state.modules.empty() && !fileExists(modulesStatePath())) {
        std::cout << "state 文件不存在: " << narrow(modulesStatePath()) << "\n";
        return 0;
    }
    std::cout << "state 文件: " << narrow(modulesStatePath()) << "\n";

    json::Value modules = json::Value::makeObject();
    for (const auto& kv : state.modules) {
        const ModuleRecord& record = kv.second;
        json::Value item = json::Value::makeObject();
        item.set("version", record.version);
        item.set("scope", record.scope);
        item.set("managed", record.managed);
        item.set("source", record.source);
        json::Value provenance = json::Value::makeObject();
        provenance.set("repo", record.repo);
        provenance.set("commit", record.commit);
        provenance.set("assetSha256", record.assetSha256);
        provenance.set("contentSha256", record.contentSha256);
        provenance.set("tag", record.tag);
        item.set("provenance", provenance);
        item.set("installedAt", record.installedAt);
        item.set("enabled", record.enabled);
        modules.set(kv.first, item);
    }
    json::Value root = json::Value::makeObject();
    root.set("schemaVersion", static_cast<long long>(state.schemaVersion));
    root.set("modules", modules);
    std::cout << json::dump(root, 2) << "\n";
    return 0;
}

} // namespace

void printHelp() {
    std::cout << "模块管理（GitHub Releases，Windows-only）\n"
              << "用法: manager mod <子命令> [参数]\n\n"
              << "  manager mod list [--json]                 列出已安装/已发现的模块\n"
              << "  manager mod install <名称>[@版本] [选项]   下载并安装模块\n"
              << "  manager mod update [名称] [--check] [--force]\n"
              << "                                            更新托管模块\n"
              << "  manager mod remove <名称> [--force]       卸载模块（运行中会先停止）\n"
              << "  manager mod verify <名称>                 校验模块完整性\n"
              << "  manager mod run <名称> [选项] [-- <参数>] 启动模块（Job + 管道 IPC + 崩溃重启）\n"
              << "  manager mod state dump                    输出全局状态\n\n"
              << "run 说明:\n"
              << "  模块以 --pipe=<管道名> 接收 IPC 管道；Ctrl+C 触发优雅停止（先 SHUTDOWN，5 秒后强制）\n"
              << "  退出码: 0 正常 / 非 0 记崩溃 5003；握手超时、帧异常记 5002；启动失败 5001\n\n"
              << "run 选项（崩溃自动重启，§10）:\n"
              << "  --restart <N>          窗口内最多自动重启次数（默认 3，0 等同关闭）\n"
              << "  --no-restart           关闭自动重启（等价 --restart 0）\n"
              << "  --restart-window <秒>  崩溃统计窗口（默认 300 秒）\n"
              << "  --restart-delay <毫秒> 每次重启前等待（默认 1000 毫秒）\n"
              << "  超限后禁用模块并上报 5003；正常退出/主动停止不触发重启\n\n"
              << "install 选项:\n"
              << "  --repo owner/repo      指定 GitHub 仓库（缺省读取 modules.json）\n"
              << "  --sha256 <hex>         指定资产 SHA-256（GitHub digest 缺失时使用）\n"
              << "  --force                允许降级 / 跳过 ABI 检查 / 强制终止占用进程\n"
              << "  --force-insecure       跳过资产完整性校验（不建议）\n\n"
              << "update 选项:\n"
              << "  --check                只检查不更新\n"
              << "  --force                允许降级 / 强制终止占用进程\n"
              << "  --force-insecure       跳过资产完整性校验（不建议）\n"
              << "  更新前若模块在运行会先优雅停止，更新成功后按原参数自动重启\n\n"
              << "数据目录: " << narrow(modulesDir()) << "\n"
              << "环境变量: GITHUB_TOKEN 提高 API 配额\n";
}

int dispatch(const std::vector<std::string>& args) {
    if (args.empty()) {
        printHelp();
        return 0;
    }
    const std::string& sub = args[0];
    const std::vector<std::string> rest(args.begin() + 1, args.end());

    if (sub == "help" || sub == "-h" || sub == "--help") {
        printHelp();
        return 0;
    }
    if (sub == "list" || sub == "ls") return cmdList(rest);
    if (sub == "install" || sub == "add") return cmdInstall(rest);
    if (sub == "update" || sub == "upgrade") return cmdUpdate(rest);
    if (sub == "remove" || sub == "uninstall" || sub == "rm") return cmdRemove(rest);
    if (sub == "verify") return cmdVerify(rest);
    if (sub == "run" || sub == "start") return cmdRun(rest);
    if (sub == "state") return cmdState(rest);

    std::cout << "未知的 mod 子命令: " << sub << "\n\n";
    printHelp();
    return 1;
}

} // namespace mods
} // namespace wbm
