#pragma once

#include <string>
#include <vector>

namespace wbm {
namespace mods {

// manager mod ...：模块发现 / 安装 / 更新 / 卸载 / 校验（规范 §15）
int dispatch(const std::vector<std::string>& args);
void printHelp();

} // namespace mods
} // namespace wbm
