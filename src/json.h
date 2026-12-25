#pragma once

#include <string>

namespace wbm {

// 轻量 JSON 字段提取，仅覆盖后端 /api/v1/app 这类简单响应
bool jsonGetString(const std::string& json, const std::string& key, std::string& out);
bool jsonGetNumber(const std::string& json, const std::string& key, long long& out);

} // namespace wbm
