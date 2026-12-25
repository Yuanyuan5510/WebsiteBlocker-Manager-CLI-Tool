#pragma once

#include <string>
#include <vector>

namespace wbm {
namespace pkg {

// 查找 pkgmgr.exe（Rust 包管理组件）
std::wstring pkgmgrPath();
bool available();

// 直接执行 pkgmgr 命令
int run(const std::vector<std::string>& args);

// manager package ...：参数原样转发
int cmdPackage(const std::vector<std::string>& args);

// manager backend install|uninstall|update|upgrade ...
int cmdBackendPackage(const std::string& subcommand,
                      const std::vector<std::string>& rest);

} // namespace pkg
} // namespace wbm
