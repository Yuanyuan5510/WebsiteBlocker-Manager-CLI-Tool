#include "util.h"

#include <windows.h>
#include <shellapi.h>

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <vector>

namespace wbm {

static std::wstring multiByteToWide(const std::string& s, UINT cp, bool* ok) {
    if (s.empty()) {
        if (ok) *ok = true;
        return std::wstring();
    }
    int len = MultiByteToWideChar(cp, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) {
        if (ok) *ok = false;
        return std::wstring();
    }
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(cp, 0, s.data(), static_cast<int>(s.size()), &out[0], len);
    if (ok) *ok = true;
    return out;
}

std::string narrow(const std::wstring& w) {
    if (w.empty()) return std::string();
    int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                                  nullptr, 0, nullptr, nullptr);
    if (len <= 0) return std::string();
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                        &out[0], len, nullptr, nullptr);
    return out;
}

std::wstring widen(const std::string& s) {
    if (s.empty()) return std::wstring();
    bool ok = false;
    std::wstring out = multiByteToWide(s, CP_UTF8, &ok);
    if (ok) return out;
    // 兼容旧文件中的 ANSI/GBK 编码
    return multiByteToWide(s, CP_ACP, nullptr);
}

std::wstring getAppDataDir() {
    const wchar_t* v = _wgetenv(L"APPDATA");
    if (v != nullptr && v[0] != L'\0') return std::wstring(v);
    wchar_t buf[MAX_PATH] = {0};
    if (GetEnvironmentVariableW(L"APPDATA", buf, MAX_PATH) > 0) return std::wstring(buf);
    return L".";
}

std::wstring getExeDir() {
    wchar_t buf[MAX_PATH] = {0};
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0) return L".";
    return dirName(std::wstring(buf, n));
}

std::wstring joinPath(const std::wstring& base, const std::wstring& child) {
    if (base.empty()) return child;
    if (child.empty()) return base;
    wchar_t last = base.back();
    if (last == L'\\' || last == L'/') return base + child;
    return base + L"\\" + child;
}

std::wstring dirName(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return L".";
    if (pos == 0) return path.substr(0, 1);
    return path.substr(0, pos);
}

bool pathExists(const std::wstring& path) {
    if (path.empty()) return false;
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES;
}

bool fileExists(const std::wstring& path) {
    if (path.empty()) return false;
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool ensureDirectory(const std::wstring& path) {
    if (path.empty()) return false;
    if (pathExists(path)) return true;

    // 逐级创建
    std::wstring current;
    size_t i = 0;
    if (path.size() >= 2 && path[1] == L':') {
        current = path.substr(0, 2);
        i = 2;
    }
    while (i <= path.size()) {
        if (i == path.size() || path[i] == L'\\' || path[i] == L'/') {
            if (!current.empty() && current != L"\\" && !pathExists(current)) {
                if (!CreateDirectoryW(current.c_str(), nullptr) &&
                    GetLastError() != ERROR_ALREADY_EXISTS) {
                    return false;
                }
            }
            if (i == path.size()) break;
            current.push_back(path[i]);
        } else {
            current.push_back(path[i]);
        }
        ++i;
    }
    return pathExists(path);
}

bool readFileUtf8(const std::wstring& path, std::string& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    std::string data;
    char buf[4096];
    DWORD read = 0;
    while (ReadFile(h, buf, sizeof(buf), &read, nullptr) && read > 0) {
        data.append(buf, read);
    }
    CloseHandle(h);

    // 去掉 UTF-8 BOM
    if (data.size() >= 3 && static_cast<unsigned char>(data[0]) == 0xEF &&
        static_cast<unsigned char>(data[1]) == 0xBB &&
        static_cast<unsigned char>(data[2]) == 0xBF) {
        data.erase(0, 3);
    }
    out = data;
    return true;
}

bool writeFileUtf8(const std::wstring& path, const std::string& data) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    DWORD written = 0;
    bool ok = true;
    if (!data.empty()) {
        ok = WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) != 0;
    }
    CloseHandle(h);
    return ok;
}

std::string trim(const std::string& s) {
    size_t b = 0;
    size_t e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return s.substr(b, e - b);
}

std::wstring trimW(const std::wstring& s) {
    size_t b = 0;
    size_t e = s.size();
    while (b < e && (s[b] == L' ' || s[b] == L'\t' || s[b] == L'\r' || s[b] == L'\n')) ++b;
    while (e > b && (s[e - 1] == L' ' || s[e - 1] == L'\t' || s[e - 1] == L'\r' || s[e - 1] == L'\n')) --e;
    return s.substr(b, e - b);
}

std::string nowLocalString() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    char buf[32] = {0};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return std::string(buf);
}

static bool shellExecuteVerb(const wchar_t* verb, const std::wstring& exe,
                             const std::wstring& args, const std::wstring& workDir,
                             std::string& error) {
    SHELLEXECUTEINFOW sei;
    ZeroMemory(&sei, sizeof(sei));
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = verb;
    sei.lpFile = exe.c_str();
    sei.lpParameters = args.empty() ? nullptr : args.c_str();
    sei.lpDirectory = workDir.empty() ? nullptr : workDir.c_str();
    sei.nShow = SW_HIDE;

    if (!ShellExecuteExW(&sei)) {
        DWORD err = GetLastError();
        if (err == ERROR_CANCELLED) {  // 1223
            error = "用户取消了管理员授权（UAC）";
        } else {
            error = "ShellExecute 失败，错误码 " + std::to_string(err);
        }
        return false;
    }
    if (sei.hProcess != nullptr) CloseHandle(sei.hProcess);
    error.clear();
    return true;
}

bool shellExecuteRunas(const std::wstring& exe, const std::wstring& args,
                       const std::wstring& workDir, std::string& error) {
    return shellExecuteVerb(L"runas", exe, args, workDir, error);
}

bool shellExecuteOpen(const std::wstring& exe, const std::wstring& args,
                      const std::wstring& workDir, std::string& error) {
    return shellExecuteVerb(L"open", exe, args, workDir, error);
}

void initConsoleUtf8() {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
}

} // namespace wbm
