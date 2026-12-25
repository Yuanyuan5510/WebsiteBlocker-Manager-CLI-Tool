#pragma once

#include <string>

namespace wbm {

// 字符串编码转换（Windows 内部使用宽字符，控制台/文件统一 UTF-8）
std::string narrow(const std::wstring& w);
std::wstring widen(const std::string& s);

// 目录与路径
std::wstring getAppDataDir();
std::wstring getExeDir();
std::wstring joinPath(const std::wstring& base, const std::wstring& child);
std::wstring dirName(const std::wstring& path);

// 文件系统
bool pathExists(const std::wstring& path);
bool fileExists(const std::wstring& path);
bool ensureDirectory(const std::wstring& path);
bool readFileUtf8(const std::wstring& path, std::string& out);
bool writeFileUtf8(const std::wstring& path, const std::string& data);

std::string trim(const std::string& s);
std::wstring trimW(const std::wstring& s);

// 本地时间 "2026-12-03 16:00:00"
std::string nowLocalString();

// 使用 UAC 提权启动程序（用于启动需要管理员权限的后端）
bool shellExecuteRunas(const std::wstring& exe, const std::wstring& args,
                       const std::wstring& workDir, std::string& error);
// 普通启动程序（用于后端 -stop）
bool shellExecuteOpen(const std::wstring& exe, const std::wstring& args,
                      const std::wstring& workDir, std::string& error);

void initConsoleUtf8();

} // namespace wbm
