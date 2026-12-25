#include "package.h"
#include "util.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <iostream>
#include <string>
#include <vector>

namespace wbm {
namespace pkg {

namespace {

std::wstring quoteArg(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos) {
        return arg;
    }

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

} // namespace

std::wstring pkgmgrPath() {
    const std::wstring dir = getExeDir();
    const wchar_t* candidates[] = {
        L"pkgmgr.exe",
        L"pkg\\pkgmgr.exe",
        L"pkg\\target\\release\\pkgmgr.exe",
    };
    for (const wchar_t* candidate : candidates) {
        std::wstring path = joinPath(dir, candidate);
        if (fileExists(path)) return path;
    }
    return std::wstring();
}

bool available() {
    return !pkgmgrPath().empty();
}

int run(const std::vector<std::string>& args) {
    const std::wstring exe = pkgmgrPath();
    if (exe.empty()) {
        std::cout << "[package] 未找到 Rust 包管理组件 pkgmgr.exe\n";
        std::cout << "  构建: powershell -ExecutionPolicy Bypass -File \""
                  << narrow(joinPath(getExeDir(), L"pkg\\build.ps1")) << "\"\n";
        return 1;
    }

    std::wstring commandLine = quoteArg(exe);
    for (const std::string& arg : args) {
        commandLine += L" ";
        commandLine += quoteArg(widen(arg));
    }

    std::vector<wchar_t> buffer(commandLine.begin(), commandLine.end());
    buffer.push_back(L'\0');

    STARTUPINFOW startup;
    ZeroMemory(&startup, sizeof(startup));
    startup.cb = sizeof(startup);

    PROCESS_INFORMATION process;
    ZeroMemory(&process, sizeof(process));

    if (!CreateProcessW(exe.c_str(), buffer.data(), nullptr, nullptr, TRUE, 0,
                        nullptr, nullptr, &startup, &process)) {
        std::cout << "[package] 启动 pkgmgr.exe 失败，错误码 "
                  << GetLastError() << "\n";
        return 1;
    }

    WaitForSingleObject(process.hProcess, INFINITE);

    DWORD exitCode = 1;
    GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return static_cast<int>(exitCode);
}

int cmdPackage(const std::vector<std::string>& args) {
    if (args.empty()) {
        return run({"help"});
    }
    return run(args);
}

int cmdBackendPackage(const std::string& subcommand,
                      const std::vector<std::string>& rest) {
    std::string mapped = subcommand;
    if (subcommand == "upgrade") mapped = "update";

    std::vector<std::string> args;
    args.push_back(mapped);
    args.push_back("backend");
    for (const std::string& arg : rest) args.push_back(arg);
    return run(args);
}

} // namespace pkg
} // namespace wbm
